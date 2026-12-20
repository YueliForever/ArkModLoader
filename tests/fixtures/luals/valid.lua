-- Run by the projection test on a registered host with no domain services.
local g, s = ark.game, ark.song_select
assert(ark.audio.is_ready() == false and g.get_clock_rate() == 1)
assert(g.set_clock_rate(1.25) == false)
local sample = g.get_clock_sample()
if sample then
    assert(math.type(sample.chart_ms) == "integer")
end
local status = g.get_not_saved_state(0)
if status.receipt then
    assert(status.receipt.run_id > 0 and status.receipt.submitted == "unknown")
end
assert(status.not_saved == false and status.receipt == nil and status.active_song_id == nil)
assert(not s.get_selection().active and s.get_selection().difficulty == 2)
assert(s.get_selected_pack() == "" and s.get_partner() == 0 and s.get_layer("") == 0)
assert(s.get_sort().ascending and s.get_sort().key == "default")
assert(s.is_pack_list_visible() and s.is_native_ui_visible())
assert(#s.get_visible_packs() == 0 and #s.get_visible_songs() == 0)
assert(s.clear_filter() and s.clear_display_override() and not s.select_song("missing"))
assert(s.on_selection_changed(function(selection)
    assert(type(selection.song_id) == "string")
end) == 0)
local ok, msg = ark.play.launch("none")
assert(ok == false and msg == "SongSelectService unavailable")
assert(ark.storage.get_bool("absent", false) == false and ark.storage.get("absent") == nil)
assert(ark.settings.get_option("absent") == nil)
assert(ark.ui.create_label(0, "hello") == 0)
ark.events.on_frame(function(dt, state)
    assert(dt > 0 and type(state.paused) == "boolean")
    return nil
end, {priority = 10})
assert(ark.replay == nil and ark.scenes.current() == nil)
local telemetry = g.get_telemetry()
assert(not telemetry.available and telemetry.source == "unavailable")
local dialog, reason = ark.platform.show_input("Title", "", "", "OK", "Cancel",
    function(accepted, text, id)
        assert(type(accepted) == "boolean" and type(text) == "string" and id > 0)
    end)
assert(dialog == nil and reason == "platform_bridge unavailable")
assert(g.preview_seek(0x100000002).error_code == "invalid_argument")
assert(g.cancel_preview(-0x100000000).error_code == "invalid_argument")
