local story = assert(ark.story)
local route = "dev.story_vn_diagnostics:route"
local act = "dev.story_vn_diagnostics:act"
local choice_entry = "dev.story_vn_diagnostics:choices"
local finish_entry = "dev.story_vn_diagnostics:after"
local key = "dev.story_vn_diagnostics.route"

assert(story.register_route({ id = route, title = "Story diagnostics" }))
assert(story.register_act({ id = act, route_id = route, title = "Diagnostics" }))
assert(story.register_entry({
    id = choice_entry,
    act_id = act,
    title = "Choose a route",
    script = [[
Guide: Choose a route for the diagnostic run.
@choice blue|Take the blue route|1
@choice amber|Take the amber route|3
@set dev.story_vn_diagnostics.route blue
@if dev.story_vn_diagnostics.route == blue goto 4
@set dev.story_vn_diagnostics.route amber
Guide: Continue to complete this entry and open the next one.
]]
}))
assert(story.register_entry({
    id = finish_entry,
    act_id = act,
    title = "Check the saved route",
    prerequisites = { choice_entry },
    script = "Guide: This entry is available after the first entry is complete."
}))

story.on_segment(function(state)
    if state.entry_id ~= choice_entry and state.entry_id ~= finish_entry then return end
    ark.log(string.format("Story probe entry=%s segment=%d waiting=%s completed=%s route=%s",
        state.entry_id, state.segment_index, tostring(state.waiting_choice),
        tostring(state.completed), story.get_var(key) or "(unset)"))
end)

local seen = {}
story.on_native_vn_command(function(event)
    if seen[event.command_type] then return end
    seen[event.command_type] = true
    ark.log(string.format("Story probe native %s entry=%s index=%d",
        event.command_type, event.entry_id, event.index))
end)

ark.events.on_scene_enter(function(name)
    if name ~= "StorySceneV2" and name ~= "VNScene" then return end
    local status = story.native_vn_status()
    ark.log(string.format("Story probe scene=%s hooks=%d entries=%d",
        name, status.hooked_vn_command_classes, status.custom_entries))
end)
