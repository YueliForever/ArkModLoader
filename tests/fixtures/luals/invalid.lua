-- This file is checked statically and never loaded by the host.
ark.audio.is_ready(1) -- expect redundant-parameter
ark.game.get_clock_rate(0) -- expect redundant-parameter
ark.game.set_clock_rate("fast") -- expect param-type-mismatch
local sample = ark.game.get_clock_sample()
print(sample.chart_ms) -- expect need-check-nil
ark.game.get_not_saved_state("old") -- expect param-type-mismatch
local receipt = ark.game.get_not_saved_state().receipt
print(receipt.best) -- expect need-check-nil
ark.song_select.select_song(42) -- expect param-type-mismatch
ark.song_select.set_sort("bogus") -- expect param-type-mismatch
ark.song_select.on_selection_changed(123) -- expect param-type-mismatch
ark.events.on_frame(false) -- expect param-type-mismatch
ark.ui.create_label("node", "title") -- expect param-type-mismatch
ark.settings.get_option(false) -- expect param-type-mismatch
ark.storage.set_num("key", {}) -- expect param-type-mismatch
---@type ArkSongSelection
local bad = {active = false} -- expect missing-fields
local ready, extra = (ark.audio.is_ready()) -- expect unbalanced-assignments
print(bad, ready, extra)
ark.platform.show_alert("Title", "Message", "OK", true) -- expect param-type-mismatch
ark.ui.set_size(1, "wide", 12) -- expect param-type-mismatch
local scene = ark.scenes.current()
print(scene.root) -- expect need-check-nil
ark.game.apply_playback({ action = "bogus_action" }) -- expect assign-type-mismatch
ark.game.apply_playback({ rate = {} }) -- expect assign-type-mismatch
local plan_st = ark.game.get_playback_status()
print(plan_st.state) -- expect need-check-nil
ark.game.get_timeline_status(1) -- expect redundant-parameter
ark.game.request_restart("bad_ms") -- expect param-type-mismatch
ark.game.set_judgement_suppressed(true, "bad_opts") -- expect param-type-mismatch
ark.audio.get_status(1) -- expect redundant-parameter
ark.audio.on_state_changed(42) -- expect param-type-mismatch
local wf = ark.audio.get_waveform_status(1)
print(wf.state) -- expect need-check-nil
local plan_r, extra_r = (ark.game.apply_playback({ action = "apply" })) -- expect unbalanced-assignments
print(plan_r, extra_r)
ark.catalog.resolve_song(123) -- expect param-type-mismatch
local res_song = ark.catalog.resolve_song("demo")
print(res_song.audio_path) -- expect need-check-nil
ark.catalog.publish_batch("not_a_list") -- expect param-type-mismatch
ark.catalog.publish_status("bad_id") -- expect param-type-mismatch
local pub_st = ark.catalog.publish_status(1)
print(pub_st.stage) -- expect need-check-nil
ark.catalog.on_revision_changed(99) -- expect param-type-mismatch
ark.catalog.pin_song(42) -- expect param-type-mismatch
ark.catalog.reclaim_retired(1) -- expect redundant-parameter
ark.catalog.delete_song(true) -- expect param-type-mismatch
ark.catalog.validate_changes("bad") -- expect param-type-mismatch
ark.vfs.resolve_host_path(123) -- expect param-type-mismatch
ark.platform.store_delete(123, "id") -- expect param-type-mismatch
ark.scenes.on_ready(42) -- expect param-type-mismatch
ark.scenes.resolve_mount("typo") -- expect param-type-mismatch
ark.scenes.register_type("demo", false) -- expect param-type-mismatch
ark.results.set_return_route(5) -- expect param-type-mismatch
ark.history.compute_grade("high") -- expect param-type-mismatch
ark.history.record_run(false) -- expect param-type-mismatch
ark.profile.set_partner("zero") -- expect param-type-mismatch
ark.play.request_launch(123) -- expect param-type-mismatch
ark.play.cancel_launch("other") -- expect param-type-mismatch
ark.song_select.off_selection_changed(true) -- expect param-type-mismatch
local receipt = ark.play.get_launch_status(1)
print(receipt.run_id) -- expect need-check-nil
local recent = ark.results.get_last_run()
print(recent.score) -- expect need-check-nil
ark.game.frame_geometry(1) -- expect redundant-parameter
ark.game.project_points("not_points") -- expect param-type-mismatch
ark.game.unproject_points(123) -- expect param-type-mismatch
ark.game.on_viewport_changed(42) -- expect param-type-mismatch
ark.game.off_viewport_changed("bad_tok") -- expect param-type-mismatch
ark.platform.capabilities(1) -- expect redundant-parameter
ark.registry.resource_budget(1) -- expect redundant-parameter
ark.fx.fade("node", 0, 255, 0.5) -- expect param-type-mismatch
ark.fx.cancel("bad_id") -- expect param-type-mismatch
ark.gfx.compile_shader(123, "src") -- expect param-type-mismatch
ark.gfx.set_shader_float(false, "u_x", 1.0) -- expect param-type-mismatch
local qv_bad = ark.gfx.get_sprite_quad_3d(1)
print(qv_bad[1]) -- expect need-check-nil
ark.input_pipeline.set_autoplay("yes") -- expect param-type-mismatch
ark.input_pipeline.on_touch_move(99) -- expect param-type-mismatch
ark.input_pipeline.set_game_input_blocked(true, "bad_opts") -- expect param-type-mismatch
ark.ui.set_z("node", 5) -- expect param-type-mismatch
ark.ui.show_toast(123) -- expect param-type-mismatch
local hit_bad = ark.ui.hit_test_node(10, 20)
print(hit_bad.handle) -- expect need-check-nil
ark.ui.tree.find_path(1, 999) -- expect param-type-mismatch
local insp_bad = ark.ui.tree.inspect(1)
print(insp_bad.rtti) -- expect need-check-nil
ark.ui.csb.on_load("*.csb", 42) -- expect param-type-mismatch
ark.settings.update_item("not_a_spec") -- expect param-type-mismatch
ark.i18n.set_locale(123) -- expect param-type-mismatch
ark.theme.register("demo", "not_a_spec") -- expect param-type-mismatch
ark.webview.open("not_opts") -- expect param-type-mismatch
ark.webview.open({ mode = "invalid_mode" }) -- expect assign-type-mismatch
ark.webview.status(1) -- expect redundant-parameter
ark.registry.diagnostics_snapshot("bad_opts") -- expect param-type-mismatch
ark.registry.register(123, "id") -- expect param-type-mismatch
local reg_desc_bad = ark.registry.get("kind", "id")
print(reg_desc_bad.owner_mod_id) -- expect need-check-nil
ark.hooks.observe("pt", 42) -- expect param-type-mismatch
ark.hooks.release("bad_handle") -- expect param-type-mismatch
ark.manager.set_enabled(123, true) -- expect param-type-mismatch
ark.manager.import_async("a.amod", 123) -- expect param-type-mismatch
ark.manager.crash_status(1) -- expect redundant-parameter
ark.replay.start_recording(123) -- expect param-type-mismatch
ark.replay.seek_playback("halfway") -- expect param-type-mismatch
local rep_pb_bad = ark.replay.get("r1")
print(rep_pb_bad.touch_count) -- expect need-check-nil
ark.modes.register_course("not_a_course") -- expect param-type-mismatch
ark.modes.set_modifier_enabled(123, true) -- expect param-type-mismatch
local mod_bad = ark.modes.get_modifier("m1")
print(mod_bad.enabled) -- expect need-check-nil
ark.world.register_chapter("not_a_chapter") -- expect param-type-mismatch
ark.world.start_attempt("m1", "s1", "hard") -- expect param-type-mismatch
ark.diagnostics.status(1) -- expect redundant-parameter
ark.updater.status(1) -- expect redundant-parameter
