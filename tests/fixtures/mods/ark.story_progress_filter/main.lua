-- Story Progress Filter Mod (migrated from PatchedGame .so hunks #4, #10, #11).
-- Hides locked story entries from Story Act/Part progress denominators (`X/Y`)
-- cleanly via StoryService verified gates (automatically restored on disable/unload).

if not ark.story or not ark.story.set_hide_locked_progress_entries then
    ark.log("warn", "剧情进度过滤需要 ark.story.set_hide_locked_progress_entries")
    return
end

local category = "features"
local enabled_key = "ark.story_progress_filter.enabled"

local function apply_state()
    local on = true
    if ark.settings and ark.settings.get_option then
        local v = ark.settings.get_option(enabled_key)
        if v ~= nil then on = (v ~= 0) end
    end
    local ok = ark.story.set_hide_locked_progress_entries(on)
    if on and not ok then
        ark.log("warn", "当前环境不支持原生剧情进度门控（例如 Houdini/签名不匹配）")
    end
end

if ark.settings then
    ark.settings.add_category(category, "功能", 20)
    ark.settings.add_toggle(enabled_key, category, "剧情计数隐藏未解锁条目",
        "章节 X/Y 进度分母仅计入已解锁条目", {"关闭", "打开"}, 1)
    if ark.settings.enable_native_page_injection then
        ark.settings.enable_native_page_injection(true)
    end
end

if ark.mod_settings then
    local syncing = false
    ark.mod_settings.add_category("story", "剧情显示", 10)
    local cur = (ark.settings and ark.settings.get_option(enabled_key)) or 1
    ark.mod_settings.add_toggle("enabled", "story", "隐藏未解锁进度条目",
        "章节 X/Y 进度分母仅计入已解锁条目", {"关闭", "打开"}, cur)
    ark.mod_settings.on_change("enabled", function(_, opt)
        if syncing then return end
        syncing = true
        if ark.settings then ark.settings.set_option(enabled_key, opt) end
        syncing = false
        apply_state()
    end)
    if ark.settings then
        ark.settings.on_change(enabled_key, function(_, opt)
            if syncing then return end
            syncing = true
            ark.mod_settings.set_option("enabled", opt)
            syncing = false
            apply_state()
        end)
    end
elseif ark.settings then
    ark.settings.on_change(enabled_key, function() apply_state() end)
end

apply_state()
ark.log("info", "剧情进度过滤已注册")
