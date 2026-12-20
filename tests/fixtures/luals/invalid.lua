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
