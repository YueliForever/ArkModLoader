-- Run by the projection test under an experimental_apis=true mod with no domain services.
local g, a = ark.game, ark.audio

local ts = g.get_timeline_status()
assert(type(ts.active) == "boolean" and type(ts.clock_rate) == "number")
assert(type(ts.write_version) == "number" and type(ts.held_failure) == "boolean")

local plan_receipt = g.apply_playback({
    action = "apply",
    rate = 1.25,
    preserve_scroll = true,
    pitch_preserve = false,
    range = { a_ms = 1000, b_ms = 5000 },
    allow_degrade = false,
    expected_scene_generation = 0,
})
assert(plan_receipt.ok == false and plan_receipt.state == "rejected" and plan_receipt.terminal == true)

local cur_status = g.get_playback_status(0)
if cur_status then
    assert(type(cur_status.plan_id) == "number" and type(cur_status.state) == "string")
end

local cancelled = g.cancel_playback(0)
assert(cancelled.terminal == true)

local recovered = g.recover_playback(false)
assert(recovered.terminal == true)

local restart_receipt = g.request_restart(1000, { expected_scene_generation = 0, timeout_ms = 3000 })
assert(restart_receipt.terminal == true)

local ast = a.get_status()
assert(type(ast.backend_ready) == "boolean" and type(ast.source_generation) == "number")
assert(type(ast.scope) == "string" and type(ast.interrupted) == "boolean")

local rate_st = a.get_rate_status()
assert(type(rate_st.requested_rate) == "number" and type(rate_st.has_applied_rate) == "boolean")
if rate_st.measured_rate then
    assert(type(rate_st.measured_rate) == "number")
end

assert(a.cancel_waveform(1) == false)
local wf_st = a.get_waveform_status(1)
if wf_st then
    assert(type(wf_st.state) == "string" and type(wf_st.terminal) == "boolean")
end

local sub_tok = a.on_state_changed(function(ev)
    assert(type(ev.kind) == "string" and type(ev.sequence) == "number" and type(ev.source_generation) == "number")
end)
assert(sub_tok == 0 and a.off_state_changed(1) == false)
