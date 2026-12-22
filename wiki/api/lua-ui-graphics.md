# Lua SDK：UI、WebView、图形特效与立绘

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，接口细节仍可能调整）。本页包含 **9 个命名空间 / 211 个 Lua 函数**。

涵盖托管式 Cocos2d-x 节点与矢量 DrawNode（`ark.ui`）、离线原生 WebView 前端界面与双向 JSON-RPC（`ark.webview`）、`.csb` 拦截补丁（`ark.ui.csb`）、全场景树检查与改造（`ark.ui.tree`）、动态 GLSL 着色器与 3D 精灵四边形（`ark.gfx`）、帧驱动 Tween 动画（`ark.fx`）、动态立绘与 Sprite3D（`ark.live_art`）、多 Mod 主题（`ark.theme`）与 `.mo` 本地化（`ark.i18n`）。

## 本页命名空间速览

| 命名空间 | 函数数 | 引入版本 | 功能简介 |
| :--- | :---: | :---: | :--- |
| [`ark.ui`](#arkui) | 95 | `0.1` | Managed Cocos2d-x nodes, overlays, buttons, modals, and vector drawing |
| [`ark.webview`](#arkwebview) | 14 | `1.2` | Sandboxed offline OS WebView surfaces for Mod popups, config UIs, and custom scenes |
| [`ark.ui.csb`](#arkuicsb) | 4 | `0.6` | CSB load interception and declarative node patching |
| [`ark.ui.tree`](#arkuitree) | 26 | `0.6` | Universal Cocos2d-x scene graph inspection and widget surgery |
| [`ark.gfx`](#arkgfx) | 21 | `0.5` | Dynamic GLSL shaders, screen FX, 3D quads, video, and presentation masks |
| [`ark.fx`](#arkfx) | 11 | `0.1` | Frame-driven tween and visual effect presets |
| [`ark.live_art`](#arklive_art) | 19 | `0.6` | Dynamic Live-Art sprites, flipbooks, and Sprite3D backends |
| [`ark.theme`](#arktheme) | 10 | `0.6` | Multi-mod UI theme tokens and asset overrides |
| [`ark.i18n`](#arki18n) | 11 | `0.6` | Gettext .mo localization and string lookup overrides |

## 常用代码示例

```lua
-- 在打歌 UILayer 上绘制自适应屏幕分辨率的矢量覆盖层
ark.events.on_scene_enter(function(scene_name)
    if scene_name ~= "GameScene" then return end
    local ui = ark.game.get_ui_layer()
    if ui == 0 or not ark.ui.is_valid(ui) then return end
    local ox, oy, vw, vh = ark.ui.get_visible_rect()
    local dn = ark.ui.create_draw_node(ui, 30)
    ark.ui.draw_solid_rect(dn, ox + vw * 0.5 - 100, oy + 40, 200, 12, 20, 24, 42, 200)
end)
```

---

## `ark.ui`

Managed Cocos2d-x nodes, overlays, buttons, modals, and vector drawing *（引入版本：`0.1`，所属契约域：`ui_tree`，共 95 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.ui.on_pause_overlay` | `(callback: fun(root: ArkNode)) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Callback receives a borrowed overlay root only. Unregister or release with owner. |
| `ark.ui.unregister_pause_overlay` | `(token: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.add_pause_button` | `(id: string, label: string, callback: fun(clicked_id: string)) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Instance-owned token, zero without a service. Remove with remove_pause_button. |
| `ark.ui.remove_pause_button` | `(token: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.find_child` | `(parent: ArkNode, name: string) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.find_child_recursive` | `(parent: ArkNode, name: string, max_depth?: integer) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.find_child_recursive_handle` | - |
| `ark.ui.get_parent` | `(node: ArkNode) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_customize_button` | `(main_menu_root: ArkNode) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_dialog_content_container` | `(dialog_root: ArkNode) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_visible_size` | `() -> number, number` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Design width and height, fallback 1280 and 720. |
| `ark.ui.get_visible_rect` | `() -> number, number, number, number` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.get_visible_rect` | Origin x and y, width and height in design coordinates. |
| `ark.ui.play_sfx` | `(sfx_id?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_content_size` | `(node: ArkNode) -> number?, number?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_scale` | `(node: ArkNode) -> number?, number?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_anchor` | `(node: ArkNode) -> number?, number?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_design_bounds` | `(node: ArkNode) -> number?, number?, number?, number?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.size_sprite` | `(node: ArkNode, width: number, height: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.size_handle_sprite` | - |
| `ark.ui.register_button` | `(node: ArkNode, modal_only: boolean, on_click: fun(), on_press?: fun(pressed: boolean)) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.unregister_button` | `(token: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.register_scroll_area` | `(node: ArkNode, modal_only: boolean, on_scroll: fun(dy: number)) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.register_scroll_rect` | `(owner_node: ArkNode, x: number, y: number, width: number, height: number, modal_only: boolean, on_scroll: fun(dy: number)) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.register_drag_rect` | `(node: ArkNode, x: number, y: number, width: number, height: number, modal_only: boolean, callback: ArkDragCallback) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.unregister_scroll_area` | `(token: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.unregister_drag_area` | `(token: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.create_sprite` | `(parent: ArkNode, path: string, z?: integer) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_sprite_handle` | - |
| `ark.ui.load_csb` | `(parent: ArkNode, csb_path: string, z?: integer) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.create_label` | `(parent: ArkNode, text: string, scale?: number, z?: integer) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_label` | Scale defaults to 1 and z to 10. Returns zero on failure. |
| `ark.ui.set_text` | `(node: ArkNode, text: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_handle_text` | - |
| `ark.ui.set_font` | `(node: integer, font_path: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Set TTF/OTF font asset path (game Fonts/* or VFS mod font) on a label node |
| `ark.ui.set_sprite_texture` | `(sprite: ArkNode, texture_path: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_handle_sprite_texture` | - |
| `ark.ui.create_dialog_panel` | `(parent: ArkNode, title: string, z?: integer) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.create_button` | `(parent: ArkNode, texture: string, label: string, x: number, y: number, width: number, height: number, z: integer\|nil, callback: fun(), modal_only?: boolean) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Nil z selects 20. Zero on failure. |
| `ark.ui.create_native_button` | `(parent: ArkNode, normal_tex: string, pressed_tex?: string, z?: integer, on_click?: fun()) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_native_button_handle` | - |
| `ark.ui.push_modal` | `(id: string, owner_or_options?: ArkNode\|ArkModalOptions) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.pop_modal` | `(id: string) -> void` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.create_bar` | `(parent: ArkNode, bg_texture: string, fill_texture: string, width: number, height: number, horizontal?: boolean, z?: integer) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_bar_progress` | `(bar: ArkNode, progress: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_bar_progress` | `(bar: ArkNode) -> number?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.remove` | `(node: ArkNode) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.remove_handle_node` | - |
| `ark.ui.is_valid` | `(node: ArkNode) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.is_handle_valid` | - |
| `ark.ui.fields` | `(node: integer) -> table\|nil` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Get the calling Mod's state table for a live node handle. The host releases its reference when the node is invalidated or the Mod unloads. |
| `ark.ui.set_pos` | `(node: ArkNode, x: number, y: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_pos` | `(node: ArkNode) -> number?, number?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_scale` | `(node: ArkNode, sx: number, sy?: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_handle_scale` | - |
| `ark.ui.set_rotation` | `(node: ArkNode, degrees: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_handle_rotation` | - |
| `ark.ui.set_position_3d` | `(node: ArkNode, x: number, y: number, z: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_rotation_3d` | `(node: ArkNode, x: number, y: number, z: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_scale_3d` | `(node: ArkNode, x: number, y: number, z: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_anchor` | `(node: ArkNode, x: number, y: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_handle_anchor` | - |
| `ark.ui.set_size` | `(node: ArkNode, width: number, height: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_visible` | `(node: ArkNode, visible: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_handle_visible` | - |
| `ark.ui.set_opacity` | `(node: ArkNode, alpha: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_handle_opacity` | Integer alpha clamps to 0..255 before byte conversion. |
| `ark.ui.set_cascade_opacity` | `(node: ArkNode, enabled: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_color` | `(node: ArkNode, red: integer, green: integer, blue: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | RGB bytes in 0..255. |
| `ark.ui.set_z` | `(node: ArkNode, z_order: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_z` | `(node: ArkNode) -> integer?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_camera_mask` | `(node: ArkNode, mask: integer, apply_children?: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.get_camera_mask` | `(node: ArkNode) -> integer?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.set_shader_float` | `(node: ArkNode, uniform: string, value: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.create_draw_node` | `(parent: ArkNode, z?: integer) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_draw_node` | - |
| `ark.ui.draw_clear` | `(node: ArkNode) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.draw_solid_rect` | `(node: ArkNode, x1: number, y1: number, x2: number, y2: number, r: integer, g: integer, b: integer, a?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.draw_solid_rect` | - |
| `ark.ui.draw_rect` | `(node: ArkNode, x1: number, y1: number, x2: number, y2: number, width: number, r: integer, g: integer, b: integer, a?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.draw_rect` | - |
| `ark.ui.draw_line` | `(node: ArkNode, x1: number, y1: number, x2: number, y2: number, width: number, r: integer, g: integer, b: integer, a?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.draw_line` | - |
| `ark.ui.draw_circle` | `(node: ArkNode, cx: number, cy: number, radius: number, r: integer, g: integer, b: integer, a?: integer, segments?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.draw_poly` | `(node: ArkNode, points: ArkPoint[]\|number[][], r: integer, g: integer, b: integer, a?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.draw_poly_outline` | `(node: ArkNode, points: ArkPoint[]\|number[][], thickness: number, r: integer, g: integer, b: integer, a?: integer, closed?: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.on_key_event` | `(handler: fun(ev: ArkPlatformKeyEvent): boolean?, opts?: ArkKeyEventOptions\|integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Register a global back-key/keyboard listener (hardware volume and power keys always pass through) |
| `ark.ui.unregister_key_event` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Unregister a previously registered key event listener |
| `ark.ui.show_toast` | `(message: string, duration_or_opts?: number\|ArkToastOptions) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Show a non-blocking in-game overlay toast banner on the active scene |
| `ark.ui.create_persistent_overlay` | `(overlay_id: string, opts?: ArkPersistentOverlayOptions) -> ArkNode?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Create or update a cross-scene persistent overlay root retained across scene transitions |
| `ark.ui.set_persistent_overlay_scenes` | `(overlay_id: string, scenes: string[]\|'all') -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Update the scene visibility filter for a persistent overlay |
| `ark.ui.destroy_persistent_overlay` | `(overlay_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Destroy a mod-owned persistent overlay container and all of its children |
| `ark.ui.get_texture_stats` | `(mod_id?: string) -> ArkTextureMemoryStats` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkUiTreeAPI.get_texture_memory_stats` | Query estimated GPU VRAM bytes, peak usage, rejections, atlas counts, active texture references, and per-mod texture breakdown |
| `ark.ui.set_texture_memory_budget` | `(budget_bytes: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_texture_memory_budget` | Set the mobile soft texture VRAM budget in bytes (256 KiB to 1 GiB) and trigger LRU eviction if over budget |
| `ark.ui.purge_unused_textures` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkUiTreeAPI.purge_unused_textures` | Actively reclaim unreferenced mod textures and trigger Cocos TextureCache::removeUnusedTextures |
| `ark.ui.create_slider` | `(parent: ArkNode, spec: ArkSliderSpec, on_change?: fun(value: number, phase: string)) -> ArkNode?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Create an interactive DrawNode + TouchRouter slider widget |
| `ark.ui.set_slider_value` | `(slider_handle: integer, value: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Set the current value of a slider widget and redraw its thumb/fill |
| `ark.ui.get_slider_value` | `(slider_handle: integer) -> number?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Query the current value of a slider widget |
| `ark.ui.get_by_id` | `(node_id: string, root?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.get_by_id` | Find a Cocos2d-x node by its semantic ark.node-ids identifier (e.g. 'ark:main-menu/bottom-actions') |
| `ark.ui.set_node_id` | `(node: integer, node_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_node_id` | Assign a semantic node ID to a managed or borrowed Cocos2d-x node |
| `ark.ui.get_node_id` | `(node: integer) -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.get_node_id` | Query the semantic node ID assigned to a Cocos2d-x node |
| `ark.ui.list_node_ids` | `(root?: ArkNode) -> ArkNodeIdEntry[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | List all semantic node IDs registered in the active scene or under an optional root handle |
| `ark.ui.hit_test_node` | `(design_x: number, design_y: number, root?: ArkNode) -> ArkNodeHitResult?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Hit-test the live scene graph at Cocos design coordinates for the interactive Node Tree Inspector |
| `ark.ui.set_axis_layout` | `(container: ArkNode, opts?: ArkAxisLayoutOptions) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_axis_layout` | Attach a horizontal/vertical AxisLayout with alignment, gap, padding, wrap, auto_grow, and idempotent auto_scale |
| `ark.ui.set_anchor_layout` | `(container: ArkNode, opts?: ArkAnchorLayoutOptions) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_anchor_layout` | Attach a 9-point Safe-Area-aware AnchorLayout to a container node |
| `ark.ui.set_anchor_layout_child` | `(container: integer, child: integer, anchor: string, offset_x?: number, offset_y?: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_anchor_layout_child` | Set a per-child 9-point anchor and offset constraint within an AnchorLayout container |
| `ark.ui.clear_layout` | `(container: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.clear_layout` | Detach any AxisLayout or AnchorLayout managed on a container node |
| `ark.ui.update_layout` | `(container: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.update_layout` | Recompute child layout positions and scales for a layout-managed container |
| `ark.ui.tap_node` | `(node: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Synthesize a native touch tap at the center of a Cocos2d-x node |
| `ark.ui.intercept_node_tap` | `(node: integer, on_tap: fun()) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Redirect a node tap with a native child button. Removing the interceptor restores the original listener. |
| `ark.ui.create_touch_region` | `(anchor: ArkNode, cx: number, cy: number, width: number, height: number, on_tap: fun()) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_touch_region` | Native hit region in anchor-local fractions, origin bottom left. Remove the returned node with ark.ui.remove. |
| `ark.ui.remove_node_interceptor` | `(id: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Unregister a node tap interceptor created by ark.ui.intercept_node_tap |
| `ark.ui.register_button_redirect` | `(node: ArkNode, on_click: fun(node: ArkNode): boolean?, priority?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.register_button_redirect` | Hook a native Cocos ui::Widget/Button click in descending priority order while preserving vanilla press animation. Return true to consume the click, or false/nil to fall through to lower priorities and vanilla behavior. |
| `ark.ui.unregister_button_redirect` | `(redirect_id: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.unregister_button_redirect` | Unregister a prioritized button redirect created by ark.ui.register_button_redirect |

---

## `ark.webview`

Sandboxed offline OS WebView surfaces for Mod popups, config UIs, and custom scenes *（引入版本：`1.2`，所属契约域：`webview`，共 14 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.webview.is_available` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | - | Returns true when the OS WebView platform backend is available on this device. |
| `ark.webview.status` | `() -> ArkWebViewStatus` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkWebViewAPI.get_status` | Returns current WebView subsystem status (backend_available, active_count, max_concurrent, in_gameplay, safe_mode). |
| `ark.webview.open` | `(opts: ArkWebViewOpenOptions) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkWebViewAPI.open` | Opens a sandboxed offline WebView modal, panel, or fullscreen overlay owned by the calling Mod. |
| `ark.webview.open_scene` | `(opts: ArkWebViewOpenOptions) -> integer?, ArkNode\|string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | - | Opens a WebView bound to a pushed/replaced custom Cocos host scene (pure or transparent hybrid_scene). Returns handle and Cocos scene root on success. |
| `ark.webview.open_settings` | `(mod_id?: string, title?: string, opts?: ArkWebViewSettingsOptions) -> integer?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | - | Opens the built-in offline WebView settings renderer for a Mod's registered ark.settings / mod.json settings (or global native settings when mod_id is omitted). |
| `ark.webview.close` | `(handle: integer, reason?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkWebViewAPI.close` | Closes an open WebView owned by the calling Mod. |
| `ark.webview.post_message` | `(handle: integer, event_name: string, payload?: any) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkWebViewAPI.post_message` | Sends a JSON-encoded event message to a WebView owned by the calling Mod. |
| `ark.webview.reply` | `(handle: integer, req_id: integer, ok: boolean, payload?: any) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkWebViewAPI.reply` | Resolves or rejects an in-flight window.arkWeb.invoke() Promise on a WebView owned by the calling Mod. |
| `ark.webview.set_visible` | `(handle: integer, visible: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkWebViewAPI.set_visible` | Shows or hides an open WebView owned by the calling Mod. |
| `ark.webview.reload` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkWebViewAPI.reload` | Reloads an open WebView's local entry document (useful during ark dev --watch hot reload). |
| `ark.webview.is_open` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `any` | `ArkWebViewAPI.is_open` | Returns true if the given WebView handle is currently open. |
| `ark.webview.close_all` | `(reason?: string) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | `ArkWebViewAPI.close_all_for_mod` | Closes all open WebViews owned by the calling Mod and returns the count closed. |
| `ark.webview.capture` | `(handle: integer, opts_or_cb: ArkWebViewCaptureOptions\|ArkWebViewCaptureCallback, cb?: ArkWebViewCaptureCallback) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | - | Asynchronously captures the current rendered frame of an open WebView (visible via PixelCopy or hidden via offscreen draw) to a local image file loadable by ark.ui.create_sprite. |
| `ark.webview.release_snapshot` | `(path: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-privileged">privileged</span> | `platform_ui` | `main_gl` | - | Deletes a temporary snapshot image previously returned by ark.webview.capture. |

---

## `ark.ui.csb`

CSB load interception and declarative node patching *（引入版本：`0.6`，所属契约域：`ui_tree`，共 4 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.ui.csb.on_load` | `(csb_pattern: string, callback: fun(csb_path: string, root: ArkNode), priority?: integer) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.register_csb_callback` | - |
| `ark.ui.csb.add_patch` | `(csb_pattern: string, ops: ArkCsbPatchOp[], priority?: integer) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.csb.remove_patch` | `(patch_id: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.csb.recent_loads` | `() -> string[]` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |

---

## `ark.ui.tree`

Universal Cocos2d-x scene graph inspection and widget surgery *（引入版本：`0.6`，所属契约域：`ui_tree`，共 26 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.ui.tree.is_ready` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.is_ready` | - |
| `ark.ui.tree.status` | `() -> ArkUiTreeStatus` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.running_scene` | `() -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.inspect` | `(node: ArkNode) -> ArkUiNodeInspect?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.children` | `(parent: ArkNode) -> ArkNode[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.dump` | `(root: ArkNode, max_depth?: integer) -> ArkUiTreeDumpEntry[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.find_path` | `(root: ArkNode, path: string) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.find_all` | `(root: ArkNode, query: ArkUiTreeQuery) -> ArkNode[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.reparent` | `(node: ArkNode, new_parent: ArkNode, z_order?: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.clone_widget` | `(source_widget: ArkNode, target_parent: ArkNode, z_order?: integer) -> ArkNode` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.clone_widget` | - |
| `ark.ui.tree.on_widget_click` | `(widget: ArkNode, on_click: fun(widget: ArkNode)) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.create_container` | `(parent: ArkNode, z_order?: integer) -> ArkNode` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.create_layout` | `(parent: ArkNode, width?: number, height?: number, clipping?: boolean, z_order?: integer) -> ArkNode` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_layout` | - |
| `ark.ui.tree.create_clipping_node` | `(parent: ArkNode, stencil?: ArkNode, z_order?: integer) -> ArkNode` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_clipping_node` | - |
| `ark.ui.tree.create_scale9_sprite` | `(parent: ArkNode, z_order?: integer) -> ArkNode` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.create_scale9_sprite` | - |
| `ark.ui.tree.set_name` | `(node: ArkNode, name: string) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_name` | - |
| `ark.ui.tree.set_tag` | `(node: ArkNode, tag: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_tag` | - |
| `ark.ui.tree.set_skew` | `(node: ArkNode, skew_x: number, skew_y: number) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_skew` | - |
| `ark.ui.tree.set_cascade_color` | `(node: ArkNode, enabled: boolean) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.remove_all_children` | `(node: ArkNode, cleanup?: boolean) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.set_widget_enabled` | `(widget: ArkNode, enabled: boolean) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_widget_enabled` | - |
| `ark.ui.tree.set_widget_touch_enabled` | `(widget: ArkNode, enabled: boolean) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_widget_touch_enabled` | - |
| `ark.ui.tree.set_widget_swallow_touches` | `(widget: ArkNode, swallow: boolean) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.set_layout_clipping` | `(layout: ArkNode, clipping: boolean) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkUiTreeAPI.set_layout_clipping` | - |
| `ark.ui.tree.set_layout_type` | `(layout: ArkNode, layout_type: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.ui.tree.force_do_layout` | `(layout: ArkNode) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | - |

---

## `ark.gfx`

Dynamic GLSL shaders, screen FX, 3D quads, video, and presentation masks *（引入版本：`0.5`，所属契约域：`graphics_media`，共 21 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.gfx.is_ready` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.is_ready` | Return true when the graphics/media subsystem is bound and ready. |
| `ark.gfx.status` | `() -> ArkGfxStatus` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Query shader, screen FX, video, presentation readiness, and active shader/pass counts. |
| `ark.gfx.compile_shader` | `(key: string, fragment_source: string) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | Compile and cache a fragment GLSL shader under key. |
| `ark.gfx.compile_shader_file` | `(key: string, vfs_path: string) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | Load and compile a fragment GLSL shader from VFS under key. |
| `ark.gfx.apply_node_shader` | `(node: ArkNode, key: string) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.apply_shader_to_handle` | Attach a compiled shader program to a managed UI/sprite node handle. |
| `ark.gfx.apply_screen_shader` | `(key: string) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.apply_screen_shader` | Activate a compiled full-screen post-processing shader pass. |
| `ark.gfx.clear_screen_shader` | `() -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.clear_screen_shader` | Remove any active full-screen post-processing shader pass. |
| `ark.gfx.set_shader_float` | `(target: ArkShaderTarget, uniform: string, value: number) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | Set a float GLSL uniform on a node handle or the active screen pass. |
| `ark.gfx.set_shader_vec2` | `(target: ArkShaderTarget, uniform: string, x: number, y: number) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | Set a vec2 GLSL uniform on a node handle or the active screen pass. |
| `ark.gfx.set_shader_vec4` | `(target: ArkShaderTarget, uniform: string, x: number, y: number, z: number, w: number) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | Set a vec4 GLSL uniform on a node handle or the active screen pass. |
| `ark.gfx.set_shader_texture` | `(target: ArkShaderTarget, uniform: string, vfs_path: string) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | - | Bind a VFS texture path to a sampler2D uniform on a node handle or the active screen pass. |
| `ark.gfx.set_sprite_quad_3d` | `(sprite: ArkNode, verts: ArkQuadVertex3DInput[]) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Update the four 3D quad vertices (1..4) of a Cocos Sprite node. |
| `ark.gfx.get_sprite_quad_3d` | `(sprite: ArkNode) -> ArkQuadVertex3D[]?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Read the four 3D quad vertices of a Cocos Sprite node, or nil if unavailable. |
| `ark.gfx.play_video` | `(resource_id: string, offset_ms?: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.play_video` | Start background video playback, or attach a video node under parent when parent is provided (returns ArkNode handle). |
| `ark.gfx.set_hud_visible` | `(visible: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Toggle gameplay HUD visibility. |
| `ark.gfx.set_health_visible` | `(visible: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Toggle gameplay recall gauge visibility. |
| `ark.gfx.set_track_visible` | `(visible: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Toggle gameplay track visibility. |
| `ark.gfx.set_track_display` | `(visible: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.set_track_display` | Toggle native gameplay track display state. |
| `ark.gfx.set_jacket_visible` | `(visible: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Toggle gameplay song jacket visibility. |
| `ark.gfx.mask_song_info` | `(masked: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.mask_song_info` | Mask or unmask song title/artist display during gameplay presentation. |
| `ark.gfx.set_ui_group_opacity` | `(node: ArkNode, opacity: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkGraphicsMediaAPI.set_ui_group_opacity` | Set cascading opacity (0..255) for a managed UI subtree. |

---

## `ark.fx`

Frame-driven tween and visual effect presets *（引入版本：`0.1`，所属契约域：`ui_tree`，共 11 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.fx.fade` | `(node: ArkNode, from_alpha: integer, to_alpha: integer, duration_sec: number, ease?: string, delay_sec?: number) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.move` | `(node: ArkNode, to_x: number, to_y: number, duration_sec: number, ease?: string, delay_sec?: number) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.scale` | `(node: ArkNode, to_sx: number, to_sy: number, duration_sec: number, ease?: string, delay_sec?: number) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.rotate` | `(node: ArkNode, from_deg: number, to_deg: number, duration_sec: number, ease?: string, delay_sec?: number) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.shake` | `(node: ArkNode, intensity_px: number, duration_sec: number) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.flash` | `(node: ArkNode, peak_opacity: integer, duration_sec: number) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.pulse` | `(node: ArkNode, min_scale: number, max_scale: number, half_period_sec: number) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.bar_to` | `(bar: ArkNode, to_progress: number, duration_sec: number, ease?: string) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.shader_float` | `(node: ArkNode, uniform: string, from_val: number, to_val: number, duration_sec: number, ease?: string) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.cancel` | `(tween_id: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.fx.cancel_node` | `(node: ArkNode) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |

---

## `ark.live_art`

Dynamic Live-Art sprites, flipbooks, and Sprite3D backends *（引入版本：`0.6`，所属契约域：`live_art`，共 19 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.live_art.is_ready` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.is_ready` | - |
| `ark.live_art.status` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.live_art.spawn` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.spawn_layered` | - |
| `ark.live_art.destroy` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.destroy_instance` | - |
| `ark.live_art.get_root` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.live_art.set_expression` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.set_expression` | - |
| `ark.live_art.trigger_motion` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.trigger_motion` | - |
| `ark.live_art.set_paused` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.live_art.set_speed` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.live_art.set_transform` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.set_instance_transform` | - |
| `ark.live_art.bind_background_character` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.live_art.unbind_background_character` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.unbind_partner_binding` | - |
| `ark.live_art.get_tilt` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.get_tilt` | - |
| `ark.live_art.set_synthetic_tilt` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.set_synthetic_tilt` | - |
| `ark.live_art.list_backends` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | - |
| `ark.live_art.is_spine_ready` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.is_spine_ready` | Return true if Arcaea 7.3.1 built-in Spine 4.2.43 symbols are verified and available. |
| `ark.live_art.spine_set_animation` | `(art_handle: integer, track_index?: integer, anim_name: string, loop?: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.spine_set_animation` | Play a Spine animation on the given track (track_index default 0, loop default true). |
| `ark.live_art.spine_add_animation` | `(art_handle: integer, track_index?: integer, anim_name: string, loop?: boolean, delay_sec?: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.spine_add_animation` | Queue a follow-up Spine animation on the given track after delay_sec. |
| `ark.live_art.spine_set_skin` | `(art_handle: integer, skin_name: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkLiveArtAPI.spine_set_skin` | Set the active skin name on a Spine live-art instance. |

---

## `ark.theme`

Multi-mod UI theme tokens and asset overrides *（引入版本：`0.6`，所属契约域：`i18n_theme`，共 10 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.theme.register_font` | `(target_vfs_path: string, host_file_path: string, priority?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Register a scoped font file override for target_vfs_path. |
| `ark.theme.register` | `(id: string, spec: ArkThemeSpec) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Register a named UI/audio/asset theme owned by this mod. |
| `ark.theme.unregister` | `(id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Unregister a theme previously registered by this mod. |
| `ark.theme.activate` | `(id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkI18nThemeAPI.activate_theme` | Activate a registered theme as the active base theme. |
| `ark.theme.deactivate` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkI18nThemeAPI.deactivate_theme` | Deactivate the currently active base theme. |
| `ark.theme.get_active` | `() -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Return the active base theme ID (empty string if none). |
| `ark.theme.list` | `() -> ArkThemeSummary[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | List all registered themes. |
| `ark.theme.bind_song` | `(song_id: string, theme_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Bind a scoped theme to a specific song_id. |
| `ark.theme.unbind_song` | `(song_id: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Remove a song-scoped theme binding owned by this mod. |
| `ark.theme.restore` | `(opts?: ArkThemeRestoreOptions\|string) -> ArkThemeRestoreReport?, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Restore base/scoped theme mounts and rewrite rules, purge VFS and TextureCache, clear optional caller VFS scopes, and report synchronized 4K/6K extra lane and judgement line asset states |

---

## `ark.i18n`

Gettext .mo localization and string lookup overrides *（引入版本：`0.6`，所属契约域：`i18n_theme`，共 11 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.i18n.is_ready` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkI18nThemeAPI.is_ready` | Return true when the localization/theme service is available. |
| `ark.i18n.status` | `() -> ArkI18nStatus` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return active locale, hook state, theme status, font override count, and lookup hits. |
| `ark.i18n.set_locale` | `(locale: string) -> nil` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkI18nThemeAPI.set_locale` | Set the active locale code (e.g. "zh-Hans", "en", "ja", or "*"). |
| `ark.i18n.get_locale` | `() -> string` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return the active locale code (defaults to "*"). |
| `ark.i18n.set` | `(key: string, value: string, locale?: string, priority?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkI18nThemeAPI.set_translation` | Register or update a single translation override owned by this mod. |
| `ark.i18n.load_table` | `(entries: table<string, string>, locale?: string, priority?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Bulk-load string key-value translation overrides; returns number of entries applied. |
| `ark.i18n.load_mo` | `(vfs_path: string, locale?: string, priority?: integer) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | `ArkI18nThemeAPI.load_mo_bytes` | Load a gettext .mo binary catalog from VFS; returns number of entries loaded. |
| `ark.i18n.remove` | `(key: string, locale?: string) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Remove a translation override previously registered by this mod. |
| `ark.i18n.clear` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Clear all translation overrides owned by this mod and return the count removed. |
| `ark.i18n.lookup` | `(key: string, fallback?: string) -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Resolve a localized string for key, returning fallback (or nil) when absent. |
| `ark.i18n.recent_keys` | `() -> string[]` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | - | `main_gl` | - | Return recently looked-up localization keys for diagnostics. |

