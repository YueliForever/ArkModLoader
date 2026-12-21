-- A15 positive LuaLS contract fixture covering unified host diagnostics and all 8 cleared A15 namespaces:
-- ark.replay.*, ark.modes.*, ark.world.*, ark.manager.*, ark.registry.*, ark.hooks.*, ark.diagnostics.*, ark.updater.*.

-- 1. Unified bounded redacted host diagnostic view (ark.registry.diagnostics_snapshot)
local diag = ark.registry.diagnostics_snapshot({ shareable = true })
print(diag.schema_version, diag.shareable_redacted, diag.truncated, diag.max_json_bytes)
if diag.host then print(diag.host.requires_restart, #diag.host.restart_reasons, diag.host.sandbox_mode) end
if diag.crash_guard then print(diag.crash_guard.safe_mode, diag.crash_guard.quarantined_count) end
if diag.platform_security then print(diag.platform_security.platform, diag.platform_security.aot_static_bridge) end
if diag.instances and diag.instances[1] then
    print(diag.instances[1].mod_id, diag.instances[1].stage, diag.instances[1].blocking_reason, diag.instances[1].posture)
end
if diag.async then
    print(diag.async.main_thread.pending, diag.async.requests.active_count, diag.async.requests.truncated)
end
if diag.session then
    print(diag.session.scene.name, diag.session.gameplay.run_id, diag.session.song_select.selection_seq)
end
if diag.catalog then
    print(diag.catalog.catalog_revision, diag.catalog.pinned_snapshot_count, #diag.catalog.recent_publish_receipts)
end
if diag.capabilities then
    print(diag.capabilities.degraded_count, diag.capabilities.binding_coverage_ratio)
    if diag.capabilities.items[1] then
        print(diag.capabilities.items[1].capability, diag.capabilities.items[1].reason, diag.capabilities.items[1].eligible)
    end
end
if diag.owners then
    print(diag.owners.timeline_preview, diag.owners.audio_bgm_control, diag.owners.modal_input_owner, #diag.owners.hook_replacements)
end
if diag.resource_budget then
    print(diag.resource_budget.total_throttled_events, diag.resource_budget.native_heap_boundary)
end

-- 2. ark.registry.*
local reg_id, reg_err = ark.registry.register("demo_kind", "demo_item", {
    description = "Demo",
    access_tier = "standard",
    attributes = { tag = "a15" },
})
print(reg_id, reg_err)
local has_desc = ark.registry.has("demo_kind", "demo_item")
local desc_item = ark.registry.get("demo_kind", "demo_item")
if desc_item then print(desc_item.owner_mod_id, desc_item.access_tier, desc_item.builtin) end
local desc_item2 = ark.registry.describe("demo_kind", "demo_item")
local desc_list = ark.registry.list("demo_kind")
local desc_kinds = ark.registry.kinds()
ark.registry.unregister("demo_kind", "demo_item")
local hp = ark.registry.host_profile()
print(has_desc, desc_item2, #desc_list, #desc_kinds, hp.build_id, hp.binding_coverage_ratio)
local api_meta, meta_err = ark.registry.api_metadata("registry", "experimental")
if api_meta and api_meta[1] then print(api_meta[1].full_name, api_meta[1].stability) else print(meta_err) end

-- 3. ark.hooks.*
local h_pts = ark.hooks.list_points()
local h_desc = ark.hooks.describe("play.before_launch")
if h_desc then print(h_desc.id, h_desc.modes.observe, h_desc.observer_count) end
local h_claim = ark.hooks.active_claim("play.before_launch")
if h_claim then print(h_claim.owner_mod_id, h_claim.priority) end
local obs_h, obs_err = ark.hooks.observe("play.before_launch", function(payload) print(payload) end, 10)
local mod_h, mod_err = ark.hooks.modify("play.before_launch", function(payload) return payload end, 5)
local rep_res = ark.hooks.claim_replace("play.before_launch", function(payload) return payload end, {
    priority = 1,
    conflict = "reject",
    reason = "a15_test",
    on_release = function(reason) print(reason) end,
})
local obs_cnt = ark.hooks.dispatch_observers("play.before_launch", { allow = true })
local mod_out, mod_cnt = ark.hooks.run_modifiers("play.before_launch", { allow = true })
local rep_ok, rep_out = ark.hooks.invoke_replacement("play.before_launch", { allow = true })
if obs_h then ark.hooks.release(obs_h) end
if mod_h then ark.hooks.release(mod_h) end
if rep_res.ok and rep_res.handle then ark.hooks.release(rep_res.handle) end
print(#h_pts, obs_err, mod_err, obs_cnt, mod_out, mod_cnt, rep_ok, rep_out)

-- 4. ark.manager.*
local mods_list = ark.manager.list_mods()
if mods_list[1] then print(mods_list[1].id, mods_list[1].enabled, mods_list[1].requires_restart) end
local en_ok, en_err = ark.manager.set_enabled("demo.mod", true)
local rel_all = ark.manager.reload_all()
local rel_one = ark.manager.reload_mod("demo.mod")
local vm_bytes = ark.manager.vm_memory_bytes()
local imp_ok, imp_err = ark.manager.import_mod("/tmp/mod")
local imp_cnt, imp_aerr, imp_ids, imp_sub = ark.manager.import_archive("/tmp/a.amod", "a.amod")
local pend_cnt, pend_err = ark.manager.import_pending()
local async_id, async_err = ark.manager.import_async("", function(cnt, err, restart, stage)
    print(cnt, err, restart, stage)
end)
local clr_ok, clr_err = ark.manager.clear_mod_data("demo.mod")
local del_ok, del_err = ark.manager.delete_mod("demo.mod")
local in_safe = ark.manager.in_safe_mode()
local exit_safe = ark.manager.exit_safe_mode()
local cq_ok = ark.manager.clear_quarantine("demo.mod")
local mods_dir = ark.manager.get_mods_dir()
local import_dir = ark.manager.get_import_dir()
local stable_ok = ark.manager.mark_boot_stable()
local metrics = ark.manager.mod_metrics()
local c_st = ark.manager.crash_status()
local s_info = ark.manager.server_info()
local ver_res = ark.manager.verify_amod("/tmp/a.amod", false)
local prof_res = ark.manager.install_profile("/tmp/p.amod", "android", "arm64-v8a", "abc")
local bak_res = ark.manager.export_backup()
local rst_res = ark.manager.restore_backup("/tmp/bak.zip")
local log_res = ark.manager.export_logs()
local sec_st = ark.manager.platform_security_status()
print(en_ok, en_err, rel_all.loaded, rel_one.ok, vm_bytes, imp_ok, imp_err, imp_cnt, imp_aerr, #imp_ids, imp_sub)
print(pend_cnt, pend_err, async_id, async_err, clr_ok, clr_err, del_ok, del_err, in_safe, exit_safe.safe_mode, cq_ok)
print(mods_dir, import_dir, stable_ok, metrics, c_st.safe_mode, s_info.mode, ver_res.ok, prof_res.ok, bak_res.ok, rst_res.ok, log_res.ok, sec_st.platform)

-- 5. ark.replay.*
ark.replay.set_auto_record(true)
local ar = ark.replay.is_auto_record()
local rec = ark.replay.is_recording()
local sr_ok, sr_err = ark.replay.start_recording("sayonarahatsukoi", 2, 1)
local stopped = ark.replay.stop_recording(true)
if stopped then print(stopped.replay_id, stopped.total_score, stopped.not_saved) end
local r_list = ark.replay.list("sayonarahatsukoi", 2)
local r_rec = ark.replay.get("r1")
if r_rec then print(r_rec.summary.song_id, r_rec.touch_count, r_rec.judge_count) end
local r_pb = ark.replay.get_pb("sayonarahatsukoi", 2)
local pb_ok, pb_err = ark.replay.start_playback("r1", { launch_song = false, free_camera = true, start_ms = 0 })
local seek_ok, seek_err = ark.replay.seek_playback(5000)
local fc_ok, fc_err = ark.replay.set_free_camera(true)
local fcp_ok, fcp_err = ark.replay.set_free_camera_pose({ pos_x = 0.0, pos_y = 1.0, pos_z = -2.0 })
local pb_st = ark.replay.get_playback_state()
local jc = ark.replay.get_judgement_counts()
ark.replay.set_judgement_hud_enabled(true)
local jh = ark.replay.is_judgement_hud_enabled()
ark.replay.set_auto_pb_ghost(true)
local apg = ark.replay.is_auto_pb_ghost()
ark.replay.set_ghost_hud_enabled(true)
local gh = ark.replay.is_ghost_hud_enabled()
local lg_ok, lg_err = ark.replay.load_ghost("r1", "PB")
local gp = ark.replay.get_ghost_pace()
local g_tok = ark.replay.on_ghost_update(function(p) print(p.score_delta, p.pace_status) end)
ark.replay.off_ghost_update(g_tok)
local rr_tok = ark.replay.on_replay_recorded(function(s) print(s.replay_id, s.cleared) end)
ark.replay.off_replay_recorded(rr_tok)
ark.replay.clear_ghost()
ark.replay.delete("r1")
print(ar, rec, sr_ok, sr_err, #r_list, r_pb, pb_ok, pb_err, seek_ok, seek_err, fc_ok, fc_err, fcp_ok, fcp_err)
print(pb_st.active, jc.pure, jh, apg, gh, lg_ok, lg_err, gp.pace_status)

-- 6. ark.modes.*
local m_ready = ark.modes.is_ready()
local rc_ok, rc_err = ark.modes.register_course({
    id = "c1",
    title = "Course 1",
    stages = { { song_id = "sayonarahatsukoi", difficulty = 2 } },
})
local c_list = ark.modes.list_courses()
local c_one = ark.modes.get_course("c1")
if c_one then print(c_one.title, #c_one.stages) end
ark.modes.select_course("c1")
local sel_c = ark.modes.get_selected_course()
local c_prog = ark.modes.get_course_progress("c1")
if c_prog then print(c_prog.best_total_score, c_prog.cleared) end
local rcp_ok, rcp_err = ark.modes.reset_course_progress("c1")
local sc_ok, sc_err = ark.modes.start_course("c1", { seed = 42, auto_launch = false })
local adv_ok, adv_err = ark.modes.advance_stage()
local act_c = ark.modes.get_active_course()
if act_c then print(act_c.run_id, act_c.current_hp, act_c.stage_count) end
local last_c = ark.modes.get_last_course()
local ab_ok = ark.modes.abort_course("done")
local ro_ok, ro_err = ark.modes.render_course_overlay({ width = 800, height = 400, hide_native_ui = false })
ark.modes.set_native_course_ui_hidden(false)
local cp_st = ark.modes.get_course_presentation()
ark.modes.clear_course_overlay()
ark.modes.unregister_course("c1")
local rm_ok, rm_err = ark.modes.register_modifier({
    id = "m1",
    name = "Mod 1",
    category = "gameplay",
    affects_gameplay = true,
    config = { strength = "1.0" },
})
local m_list = ark.modes.list_modifiers("gameplay")
local m_one = ark.modes.get_modifier("m1")
if m_one then print(m_one.name, m_one.enabled) end
local m_act = ark.modes.get_active_modifiers()
local sm_ok, sm_info = ark.modes.set_modifier_enabled("m1", true, true)
local m_en = ark.modes.is_modifier_enabled("m1")
local m_gp = ark.modes.has_gameplay_modifiers()
local m_cf = ark.modes.list_conflicts("m1")
local mc_ok, mc_err = ark.modes.set_modifier_config("m1", "strength", 2.0)
local mc_val = ark.modes.get_modifier_config("m1", "strength")
local mc_tok = ark.modes.on_modifiers_changed(function(ids) print(#ids) end)
ark.modes.off_modifiers_changed(mc_tok)
local ce_tok = ark.modes.on_course_event(function(ev, run) print(ev, run.course_id) end)
ark.modes.off_course_event(ce_tok)
ark.modes.unregister_modifier("m1")
print(m_ready, rc_ok, rc_err, #c_list, sel_c, rcp_ok, rcp_err, sc_ok, sc_err, adv_ok, adv_err, last_c, ab_ok, ro_ok, ro_err, cp_st.active)
print(rm_ok, rm_err, #m_list, #m_act, sm_ok, sm_info, m_en, m_gp, #m_cf, mc_ok, mc_err, mc_val)

-- 7. ark.world.*
local wc_ok, wc_err = ark.world.register_chapter({ id = "ch1", title = "Ch 1", order = 1 })
local wm_ok, wm_err = ark.world.register_map({
    id = "map1",
    chapter_id = "ch1",
    title = "Map 1",
    steps = { { required_steps = 10.0, reward = { id = "rw1", kind = "item", amount = 1 } } },
})
local w_chs = ark.world.list_chapters()
local w_maps = ark.world.list_maps("ch1")
local w_map = ark.world.get_map("map1")
if w_map then print(w_map.title, #w_map.steps) end
ark.world.select_chapter("ch1")
ark.world.select_map("map1")
ark.world.select_step(0)
local w_prog = ark.world.get_progress("map1")
if w_prog then print(w_prog.current_step, w_prog.completed) end
local w_step = ark.world.compute_step({ map_id = "map1", step_index = 0, song_id = "sayonarahatsukoi", difficulty = 2, score = 9800000, cleared = true })
local wa_ok, wa_err = ark.world.start_attempt("map1", "sayonarahatsukoi", 2)
local wa_can = ark.world.cancel_pending_attempt()
local wr_ok, wr_err = ark.world.reset_progress("map1")
local wmo_ok, wmo_err = ark.world.render_map_overlay({ map_id = "map1", max_visible_tiles = 6 })
ark.world.play_step_animation(0, 1, 0.5, false)
ark.world.set_native_map_hidden(false)
local wps = ark.world.get_presentation_state()
ark.world.clear_map_overlay()
print(wc_ok, wc_err, wm_ok, wm_err, #w_chs, #w_maps, w_step, wa_ok, wa_err, wa_can, wr_ok, wr_err, wmo_ok, wmo_err, wps.active)

-- 8. ark.diagnostics.* & ark.updater.*
local dst = ark.diagnostics.status()
print(dst.session_id, dst.pending_count, dst.safe_mode, dst.upload_state)
local ust = ark.updater.status()
print(ust.state, ust.current_version, ust.update_available, ust.progress_percent)
