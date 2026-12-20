-- A14 positive LuaLS contract fixture covering unified geometry, platform capabilities,
-- tiered resource budgets, and all cleared A14/related namespaces.
local geom = ark.game.frame_geometry()
print(geom.frame_id, geom.scene_generation, geom.viewport_generation, geom.safe_area.left, geom.mirrored)

local proj, perr = ark.game.project_points({ { x = 0.0, y = 0.0, z = 0.0 } }, geom.scene_generation)
if proj and proj[1] then print(proj[1].x, proj[1].y, proj[1].visible) else print(perr) end

local rays, uerr = ark.game.unproject_points({ { x = 640.0, y = 360.0 } }, geom.scene_generation)
if rays and rays[1] then print(rays[1].origin.x, rays[1].direction.z) else print(uerr) end

local vp_tok = ark.game.on_viewport_changed(function(ev)
    print(ev.viewport_generation, ev.pixel_ratio, ev.safe_area.top)
end)
ark.game.off_viewport_changed(vp_tok)

local caps = ark.platform.capabilities()
print(caps.platform, caps.supported_mask, caps.toast, caps.text_input_dialog, caps.file_picker)

local budget = ark.registry.resource_budget()
print(budget.instance.posture, budget.instance.strikes, budget.global.native_heap_boundary)
local ui_bucket = budget.instance.buckets["ui_nodes"]
if ui_bucket then print(ui_bucket.current, ui_bucket.peak, ui_bucket.limit, ui_bucket.rejections) end

local root = ark.ui.tree.running_scene()
local btn = ark.ui.get_customize_button(root)
local dlg = ark.ui.get_dialog_content_container(root)
ark.ui.play_sfx(13)
local cw, ch = ark.ui.get_content_size(btn)
local sx, sy = ark.ui.get_scale(btn)
local ax, ay = ark.ui.get_anchor(btn)
local cx, cy, bw, bh = ark.ui.get_design_bounds(btn)
print(dlg, cw, ch, sx, sy, ax, ay, cx, cy, bw, bh)

local btok = ark.ui.register_button(btn, false, function() end, function(p) print(p) end)
ark.ui.unregister_button(btok)
local stok = ark.ui.register_scroll_area(btn, false, function(dy) print(dy) end)
ark.ui.unregister_scroll_area(stok)
local srtok = ark.ui.register_scroll_rect(root, 0, 0, 100, 100, false, function(dy) print(dy) end)
ark.ui.unregister_scroll_area(srtok)
local csb_n = ark.ui.load_csb(root, "layouts/dialog/Dialog.csb", 5)
ark.ui.set_sprite_texture(csb_n, "img/test.png")
local dp = ark.ui.create_dialog_panel(root, "Title", 40)
local nb = ark.ui.create_native_button(dp, "a.png", "b.png", 1, function() end)
local bar = ark.ui.create_bar(dp, "bg.png", "fill.png", 200, 16, true, 2)
ark.ui.set_bar_progress(bar, 0.5)
local bp = ark.ui.get_bar_progress(bar)
local px, py = ark.ui.get_pos(nb)
ark.ui.set_scale(nb, 1.0, 1.0)
ark.ui.set_rotation(nb, 0.0)
ark.ui.set_position_3d(nb, 0.0, 0.0, 0.0)
ark.ui.set_rotation_3d(nb, 0.0, 0.0, 0.0)
ark.ui.set_scale_3d(nb, 1.0, 1.0, 1.0)
ark.ui.set_cascade_opacity(nb, true)
ark.ui.set_z(nb, 10)
local gz = ark.ui.get_z(nb)
ark.ui.set_camera_mask(nb, 1, false)
local gm = ark.ui.get_camera_mask(nb)
ark.ui.set_shader_float(nb, "u_time", 1.0)
ark.ui.draw_circle(nb, 10, 10, 5, 255, 255, 255, 200, 16)
ark.ui.draw_poly_outline(nb, { { x = 0, y = 0 }, { x = 10, y = 0 } }, 2.0, 255, 0, 0, 255, true)
print(bp, px, py, gz, gm)

local ktok = ark.ui.on_key_event(function(ev)
    print(ev.key_code, ev.key_name, ev.action, ev.ctrl)
    return false
end, { priority = 5, scenes = { "MainMenuScene" } })
ark.ui.unregister_key_event(ktok)
ark.ui.show_toast("Hello", { duration = 1.5, position = "bottom", parent = root })
local ov, ov_err = ark.ui.create_persistent_overlay("hud", { z_order = 9000, visible = true, scenes = { "*" } })
print(ov, ov_err)
local tex_st = ark.ui.get_texture_stats()
print(tex_st.total_bytes, tex_st.peak_bytes, tex_st.rejections)
local sl = ark.ui.create_slider(root, { x = 100, y = 100, width = 200, height = 24, min = 0, max = 1, value = 0.5 }, function(v, ph)
    print(v, ph)
end)
print(sl)
local ids = ark.ui.list_node_ids(root)
if ids[1] then print(ids[1].handle, ids[1].node_id) end
local hit = ark.ui.hit_test_node(640, 360, root)
if hit then print(hit.handle, hit.z_order, hit.visible) end
ark.ui.set_axis_layout(root, { axis = "row", main_align = "center", gap = 8, respect_safe_area = true })
ark.ui.set_anchor_layout(root, { anchor = "top_right", margin = 12, respect_safe_area = true })

local tw1 = ark.fx.fade(nb, 0, 255, 0.25, "out_quad", 0.0)
local tw2 = ark.fx.move(nb, 10, 20, 0.3)
local tw3 = ark.fx.scale(nb, 1.1, 1.1, 0.2)
local tw4 = ark.fx.rotate(nb, 0, 90, 0.2)
local tw5 = ark.fx.shake(nb, 4.0, 0.2)
local tw6 = ark.fx.flash(nb, 255, 0.1)
local tw7 = ark.fx.pulse(nb, 0.9, 1.1, 0.4)
local tw8 = ark.fx.bar_to(bar, 1.0, 0.2)
local tw9 = ark.fx.shader_float(nb, "u_t", 0.0, 1.0, 0.5)
ark.fx.cancel(tw1)
ark.fx.cancel_node(nb)
print(tw2, tw3, tw4, tw5, tw6, tw7, tw8, tw9)

if ark.ui.tree.is_ready() then
    local ts = ark.ui.tree.status()
    print(ts.bound, ts.active_csb_patches)
    local info = ark.ui.tree.inspect(root)
    if info then print(info.rtti, info.child_count, info.text) end
    local ch_list = ark.ui.tree.children(root)
    local dump = ark.ui.tree.dump(root, 4)
    local pnode = ark.ui.tree.find_path(root, "top/title")
    local matches = ark.ui.tree.find_all(root, { name_contains = "btn", max_depth = 6, limit = 16 })
    ark.ui.tree.reparent(nb, root, 1)
    local cl = ark.ui.tree.clone_widget(nb, root, 2)
    ark.ui.tree.on_widget_click(cl, function(w) print(w) end)
    local cont = ark.ui.tree.create_container(root, 0)
    local lay = ark.ui.tree.create_layout(cont, 200, 100, true, 0)
    local clip = ark.ui.tree.create_clipping_node(cont, lay, 0)
    local s9 = ark.ui.tree.create_scale9_sprite(cont, 0)
    ark.ui.tree.set_name(s9, "bg")
    ark.ui.tree.set_tag(s9, 7)
    ark.ui.tree.set_skew(s9, 0.0, 0.0)
    ark.ui.tree.set_cascade_color(s9, true)
    ark.ui.tree.remove_all_children(clip, true)
    ark.ui.tree.set_widget_enabled(lay, true)
    ark.ui.tree.set_widget_touch_enabled(lay, true)
    ark.ui.tree.set_widget_swallow_touches(lay, false)
    ark.ui.tree.set_layout_clipping(lay, true)
    ark.ui.tree.set_layout_type(lay, 1)
    ark.ui.tree.force_do_layout(lay)
    print(#ch_list, #dump, pnode, #matches)
end

local csb_cb = ark.ui.csb.on_load("*.csb", function(path, r) print(path, r) end, 0)
local csb_p = ark.ui.csb.add_patch("Dialog.csb", { { path = "title", visible = true, color = { r = 255, g = 255, b = 255 } } }, 1)
ark.ui.csb.remove_patch(csb_p)
local recent_csb = ark.ui.csb.recent_loads()
print(csb_cb, #recent_csb)

ark.settings.update_item({ id = "demo", title = "Demo", options = { "Off", "On" }, on_action = function() end })

if ark.gfx.is_ready() then
    local gs = ark.gfx.status()
    print(gs.shader_ready, gs.compiled_shader_count)
    ark.gfx.compile_shader("k", "void main(){}")
    ark.gfx.compile_shader_file("k2", "shaders/a.fsh")
    ark.gfx.apply_node_shader(nb, "k")
    ark.gfx.apply_screen_shader("k")
    ark.gfx.set_shader_float("screen", "u_a", 1.0)
    ark.gfx.set_shader_vec2(nb, "u_v2", 1.0, 2.0)
    ark.gfx.set_shader_vec4("screen", "u_v4", 1.0, 2.0, 3.0, 4.0)
    ark.gfx.set_shader_texture(nb, "u_tex", "img/a.png")
    ark.gfx.clear_screen_shader()
    ark.gfx.set_sprite_quad_3d(nb, { { x = 0, y = 0, z = 0 }, { x = 1, y = 0, z = 0 }, { x = 0, y = 1, z = 0 }, { x = 1, y = 1, z = 0 } })
    local qv = ark.gfx.get_sprite_quad_3d(nb)
    if qv and qv[1] then print(qv[1].x, qv[1].u) end
    local vok = ark.gfx.play_video("vid.mp4", 0)
    local vnode = ark.gfx.play_video("vid.mp4", 0, root, 1)
    ark.gfx.set_hud_visible(true)
    ark.gfx.set_health_visible(true)
    ark.gfx.set_track_visible(true)
    ark.gfx.set_track_display(true)
    ark.gfx.set_jacket_visible(true)
    ark.gfx.mask_song_info(false)
    ark.gfx.set_ui_group_opacity(root, 200)
    print(vok, vnode)
end

if ark.input_pipeline.is_ready() then
    local ips = ark.input_pipeline.status()
    print(ips.installed, ips.gesture_rule_count)
    local gr = ark.input_pipeline.register_gesture_rule({ timing_ms = 1000, min_x = -100, max_x = 100 }, function(tid, clk, d)
        print(tid, clk, d)
    end)
    local da = ark.input_pipeline.register_dynamic_area(1, function(clk)
        print(clk)
        return { active = true, plane = "xy", min_x = -1, max_x = 1, min_v = 0, max_v = 2 }
    end)
    ark.input_pipeline.set_arctap_horizontal_span(1, 0.0, 100.0)
    local tm = ark.input_pipeline.on_touch_move(function(clk, fingers)
        if fingers[1] then print(clk, fingers[1].touch_id, fingers[1].screen_x) end
    end)
    local af = ark.input_pipeline.get_active_fingers()
    local ct = ark.input_pipeline.on_continuous_tick(function(clk) print(clk) end)
    ark.input_pipeline.set_autoplay(false, 0)
    ark.input_pipeline.set_timing_windows({ max_pure_ms = 25, pure_ms = 50, far_ms = 100, lost_ms = 120 })
    ark.input_pipeline.clear_timing_windows()
    ark.input_pipeline.set_game_input_blocked(true, { block_touch = true, allow_ui_overlays = true })
    ark.input_pipeline.unregister(gr)
    ark.input_pipeline.unregister(da)
    ark.input_pipeline.unregister(tm)
    ark.input_pipeline.unregister(ct)
    print(#af)
end

if ark.i18n.is_ready() then
    local ist = ark.i18n.status()
    ark.i18n.set_locale("zh-Hans")
    local loc = ark.i18n.get_locale()
    ark.i18n.set("k", "v", "zh-Hans", 10)
    ark.i18n.load_table({ a = "1", b = "2" }, "*", 0)
    ark.i18n.load_mo("i18n/zh.mo", "zh-Hans", 5)
    ark.i18n.remove("k", "zh-Hans")
    ark.i18n.clear()
    local tr = ark.i18n.lookup("k", "fallback")
    local rk = ark.i18n.recent_keys()
    print(ist.locale, loc, tr, #rk)
end

ark.theme.register_font("Fonts/L2.ttf", "/tmp/a.ttf", 200)
ark.theme.register("demo", { name = "Demo", priority = 100, assets = { a = "b" }, rewrite_rules = { { pattern = "img/*", target = "x/*" } } })
ark.theme.activate("demo")
local act = ark.theme.get_active()
local tlist = ark.theme.list()
ark.theme.bind_song("sayonarahatsukoi", "demo")
ark.theme.unbind_song("sayonarahatsukoi")
local rep, rerr = ark.theme.restore({ clear_base = true, purge_textures = true })
ark.theme.deactivate()
ark.theme.unregister("demo")
if rep then print(rep.restored, #rep.synced_assets, act, #tlist) else print(rerr) end

local wst = ark.webview.status()
print(wst.backend_available, wst.active_count)
local wh, werr = ark.webview.open({
    entry = "ui/index.html",
    mode = "modal",
    allowed_events = { "ping" },
    allowed_methods = { "get_state" },
    on_message = function(ev, payload, h) print(ev, payload, h) end,
    on_invoke = function(method, payload, reply, h, rid)
        print(method, payload, h, rid)
        reply(true, { ok = true })
        return nil
    end,
    on_close = function(reason, h) print(reason, h) end,
    on_ready = function(h) print(h) end,
})
local wsh, wroot = ark.webview.open_scene({ entry = "ui/scene.html", mode = "hybrid_scene", transparent = true })
local wset, wserr = ark.webview.open_settings("demo", "Settings", { category = "general", on_close = function() end })
print(wh, werr, wsh, wroot, wset, wserr)
