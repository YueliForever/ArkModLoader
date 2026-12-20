local scenes, play = ark.scenes, ark.play
local state = scenes.snapshot()
if state and state.ready and state.interactive then
    local ticket = play.request_launch("demo", 2, { expected_scene_generation = state.generation })
    if ticket then
        local receipt = play.get_launch_status(ticket)
        if receipt and receipt.phase == "succeeded" then
            local run = play.current_run()
            if run then assert(run.run_id == receipt.run_id) end
        else
            play.cancel_launch(ticket)
        end
    end
end
local token = scenes.on_ready(function(view) print(view.name, view.generation) end)
scenes.unsubscribe(token)
local mount = scenes.resolve_mount("home")
if mount then scenes.release_mount(mount.token) end
local selection = ark.song_select.on_selection_changed(function(item) print(item.model_revision) end)
ark.song_select.off_selection_changed(selection)
local last = ark.results.get_last_run()
if last then print(last.run_id, last.asset_revision) end
local best = ark.history.get_best("demo", 2)
if best then print(best.best_grade) end
print(ark.profile.get().display_name)
