-- =============================================================================
-- ark.partner_skill_demo — Reference External Manifest v2 Partner Skill Mod
--
-- Demonstrates:
--   * External skill authored outside the in-game Partner Studio editor
--   * Declarative `config_schema_json` rendered dynamically by Partner Studio
--   * Multi-event v2 callbacks: on_partner_selected, on_interact,
--     on_combo_milestone, on_judge, on_settle
--   * Strict offline isolation (`requires_offline = true`) & automatic cleanup
-- =============================================================================

local SKILL_ID = "ark.skill.starlight_resonance"

local CONFIG_SCHEMA = {
    type = "object",
    properties = {
        combo_step = {
            type = "integer",
            title = "连击触发间隔 (Combo Step)",
            description = "每达成多少连击触发一次星辉共鸣与血量回复",
            default = 50,
            minimum = 10,
            maximum = 500,
            step = 10,
        },
        hp_bonus = {
            type = "number",
            title = "共鸣回忆率回复 (+HP)",
            description = "每次连击里程碑额外回复的回忆率",
            default = 3.5,
            minimum = 0.0,
            maximum = 20.0,
            step = 0.5,
        },
        cutin_enabled = {
            type = "boolean",
            title = "启用技能演出 Cut-in",
            description = "触发连击共鸣时显示技能演出横幅",
            default = true,
        },
        caption_style = {
            type = "string",
            title = "演出台词风格",
            description = "选择触发共鸣时展示的短句",
            enum = { "星辉共鸣", "Starlight Resonance", "静谧闪耀" },
            default = "星辉共鸣",
        },
    },
}

local function register_demo_skill()
    if not (ark and ark.partners and ark.partners.register_skill) then
        if ark and ark.log then
            ark.log("warn", "[ark.partner_skill_demo] ark.partners extension not available")
        end
        return false
    end

    local schema_json = (ark.json and ark.json.encode) and ark.json.encode(CONFIG_SCHEMA) or "{}"

    local ok = ark.partners.register_skill({
        id = SKILL_ID,
        name = "星辉共鸣 (Starlight Resonance)",
        description = "离线演示技能：按配置连击间隔触发共鸣演出并回复回忆率，并在互动与结算时响应搭档事件。",
        gauge_kind = "normal",
        initial_hp = 0.0,
        max_hp = 100.0,
        clear_threshold = 70.0,
        fail_on_zero = false,
        hide_lifebar = false,
        world_step_multiplier = 1.0,
        requires_offline = true,
        combo_milestone_step = 50,
        hp_threshold = 20.0,
        config_schema_json = schema_json,

        on_partner_selected = function(ctx, cfg)
            if ark and ark.log then
                ark.log("info", "[ark.partner_skill_demo] Selected partner=" .. tostring(ctx and ctx.partner_id)
                    .. " style=" .. tostring(cfg and cfg.caption_style or "星辉共鸣"))
            end
            return {}
        end,

        on_interact = function(ctx, cfg)
            if ark and ark.log then
                ark.log("debug", "[ark.partner_skill_demo] Interact zone=" .. tostring(ctx and ctx.zone_id)
                    .. " scene=" .. tostring(ctx and ctx.scene_name))
            end
            return {}
        end,

        on_combo_milestone = function(ctx, cfg)
            local step = tonumber(cfg and cfg.combo_step) or 50
            local combo = tonumber(ctx and ctx.combo) or 0
            if step < 10 then step = 10 end
            if combo > 0 and (combo % step) == 0 then
                local bonus = tonumber(cfg and cfg.hp_bonus) or 3.5
                local show_cutin = (cfg == nil) or (cfg.cutin_enabled ~= false)
                local caption = tostring((cfg and cfg.caption_style) or "星辉共鸣") .. " ×" .. tostring(combo)
                return {
                    hp_delta = bonus,
                    trigger_cutin = show_cutin,
                    cutin_caption = caption,
                }
            end
            return {}
        end,

        on_settle = function(ctx, _cfg)
            if ark and ark.log then
                local tag = (ctx and ctx.pure_memory) and "PM"
                    or ((ctx and ctx.full_recall) and "FR"
                    or ((ctx and ctx.cleared) and "CLEAR" or "TRACK_LOST"))
                ark.log("info", "[ark.partner_skill_demo] Settle partner=" .. tostring(ctx and ctx.partner_id)
                    .. " outcome=" .. tag)
            end
            return {}
        end,
    })

    if ark and ark.log then
        ark.log("info", "[ark.partner_skill_demo] Registered " .. SKILL_ID .. " ok=" .. tostring(ok))
    end
    return ok == true
end

register_demo_skill()
