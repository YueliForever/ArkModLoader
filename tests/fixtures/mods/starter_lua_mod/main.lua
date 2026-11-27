ark.log("info", "Lua starter loaded")

ark.events.on_scene_enter(function(scene_name)
    ark.log("info", "Lua starter entered " .. scene_name)
end)
