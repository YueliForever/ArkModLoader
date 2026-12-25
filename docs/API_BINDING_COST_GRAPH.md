# ArkModLoader API → Binding Maintenance Cost Graph

> **AUTO-GENERATED — DO NOT HAND-EDIT.**
> Regenerate with `python tools/gen_api_binding_cost_graph.py`.
> Verified automatically by `python tools/check_generated_artifacts.py`.

## 1. Methodology & Binding Universe

- **Profiles Analyzed (5)**: `android-arm64-74c3213a` (6.15.0), `android-arm64-831159a0` (7.3.1), `android-arm64-bddf7389` (7.3.1c), `ios-arm64-c2e0da47` (6.15.0), `ios-arm64-e0598f23` (7.3.1)
- **Cost Score Formula (per unique binding key)**:
  - Base weights: `code_patch=12`, `struct_offset=5`, `data_rva=4`, `vtable_slot=2`, `symbol=1`, `rtti=1`.
  - Empirical cross-version churn bonus (per structural value shift observed across verified profiles): `code_patch=+4`, `struct_offset=+3`, `vtable_slot=+2`.
- **Provenance Sources**: `module.yaml` / `extensions/*/mod.json` (`required_binding_keys`, build links, Lua domain port providers), `bindings/generated/` and `bindings/game/views/` (typed View method attribution), `sdk/idl/*.yaml` (50 Lua namespaces, 35 C-ABI headers), and `mods_builtin/` + `examples/` Lua call sites.

| Binding Category | Profile Universe | Structural Cross-Version Churn (6.x ↔ 7.3.1 ↔ 7.3.1c) |
| :--- | ---: | ---: |
| Verified Symbols (`symbols`) | 276 | *(RVA relocates every build; handled by `FunctionRelocator`)* |
| VTable Slots (`vtable_slots`) | 175 | **11** |
| Struct Offsets (`struct_offsets`) | 397 | **177** |
| Data RVAs (`data_rvas`) | 23 | *(RVA relocates every build)* |
| Code Patches (`code_patches`) | 6 | **5** |
| RTTI Targets (`rtti`) | 79 | 0 missing |

- **Lua API Coverage Snapshot**: **375/959** functions (39.1%) referenced across `mods_builtin/` + `examples/`; **15/50** Lua namespaces carry zero direct game-binary binding cost (pure host/infra services).

## 2. Runtime Modules & Standalone Extensions Ranked by Direct Binding Cost

| Component | Layer | Direct Cost | Transitive Cost | Symbols | VTables | Offsets | Data RVAs | Patches | RTTI | Churned Keys |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `gameplay` | `kernel` | **1383** | 2329 | 34 | 34 | 197 | 0 | 0 | 8 | 85 |
| `ui_bridge` | `kernel` | **388** | 388 | 4 | 52 | 47 | 0 | 0 | 0 | 13 |
| `chart_pipeline` | `kernel` | **354** | 611 | 27 | 11 | 37 | 6 | 3 | 0 | 11 |
| `note_pipeline` | `kernel` | **284** | 338 | 7 | 17 | 36 | 0 | 0 | 0 | 21 |
| `input_pipeline` | `kernel` | **179** | 2361 | 8 | 3 | 33 | 0 | 0 | 0 | 0 |
| `native_menu` | `kernel` | **153** | 2432 | 14 | 18 | 13 | 2 | 0 | 0 | 10 |
| `timing` | `kernel` | **146** | 1115 | 4 | 1 | 25 | 0 | 0 | 0 | 5 |
| `live_catalog` | `kernel` | **130** | 943 | 29 | 1 | 18 | 0 | 0 | 0 | 3 |
| `scene_lifecycle` | `kernel` | **120** | 500 | 15 | 3 | 10 | 0 | 0 | 19 | 4 |
| `telemetry` | `kernel` | **96** | 96 | 2 | 2 | 16 | 0 | 0 | 1 | 3 |
| `audio` | `kernel` | **94** | 531 | 13 | 0 | 12 | 0 | 0 | 0 | 3 |
| `song_select` | `kernel` | **76** | 2371 | 1 | 1 | 9 | 0 | 0 | 4 | 4 |
| `ark.partners` | `extension` | **72** | 2573 | 5 | 6 | 5 | 0 | 2 | 0 | 2 |
| `touch` | `kernel` | **70** | 393 | 0 | 1 | 13 | 0 | 0 | 1 | 1 |
| `gfx` | `kernel` | **69** | 2359 | 21 | 4 | 5 | 0 | 0 | 0 | 5 |
| `ark.story` | `extension` | **56** | 2519 | 0 | 8 | 3 | 0 | 1 | 3 | 2 |
| `isolation` | `kernel` | **54** | 54 | 8 | 0 | 8 | 0 | 0 | 0 | 2 |
| `catalog` | `kernel` | **45** | 385 | 0 | 0 | 9 | 0 | 0 | 0 | 0 |
| `net` | `kernel` | **27** | 72 | 2 | 0 | 5 | 0 | 0 | 0 | 0 |
| `anomaly` | `kernel` | **12** | 66 | 0 | 2 | 1 | 0 | 0 | 0 | 1 |
| `ark.live_art` | `extension` | **3** | 2465 | 1 | 1 | 0 | 0 | 0 | 0 | 0 |
| `i18n_theme` | `kernel` | **2** | 2373 | 0 | 0 | 0 | 0 | 0 | 2 | 0 |
| `storage` | `kernel` | **2** | 56 | 2 | 0 | 0 | 0 | 0 | 0 | 0 |
| `director_tick` | `kernel` | **1** | 1 | 0 | 0 | 0 | 0 | 0 | 1 | 0 |
| `lifecycle_hooks` | `kernel` | **1** | 1 | 0 | 0 | 0 | 0 | 0 | 1 | 0 |
| `ark.world` | `extension` | **0** | 2573 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.modes` | `extension` | **0** | 2468 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.replay` | `extension` | **0** | 2468 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.scenecontrol` | `extension` | **0** | 2333 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.diagnostics` | `extension` | **0** | 920 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.updater` | `extension` | **0** | 807 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |

> Zero-binding pure-host components (13): `ark_loader`, `c_abi_bridge`, `data`, `host_base`, `ipc`, `mod_discovery`, `platform_bridge`, `registry`, `safety`, `script_host`, `vfs`, `wasm_host`, `webview`.

## 3. Lua SDK Namespaces Ranked by Binding Cost & Mod Coverage

| Lua Namespace | Domain | Functions | Used in Built-in/Examples | Direct Cost | Transitive Cost | Direct Offsets | Direct VTables | Direct Symbols | Direct Patches | Churned | Backing Component(s) |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| `ark.game` | `gameplay` | 88 | 31/88 (35%) | **1874** | 2329 | 260 | 69 | 53 | 0 | 112 | `catalog`, `gameplay`, `isolation`, `note_pipeline`, `telemetry`, `timing`, `ui_bridge` |
| `ark.scenes` | `lua_services` | 34 | 20/34 (59%) | **1782** | 2371 | 240 | 69 | 43 | 0 | 101 | `gameplay`, `registry`, `scene_lifecycle`, `song_select`, `ui_bridge`, `vfs` |
| `ark.song_select` | `lua_services` | 24 | 2/24 (8%) | **1699** | 2371 | 235 | 66 | 38 | 0 | 97 | `catalog`, `gameplay`, `song_select`, `storage`, `ui_bridge` |
| `ark.play` | `lua_services` | 10 | 6/10 (60%) | **1699** | 2371 | 235 | 66 | 38 | 0 | 97 | `catalog`, `gameplay`, `song_select`, `storage`, `ui_bridge` |
| `ark.results` | `lua_services` | 5 | 1/5 (20%) | **1699** | 2371 | 235 | 66 | 38 | 0 | 97 | `catalog`, `gameplay`, `song_select`, `storage`, `ui_bridge` |
| `ark.audio` | `lua_services` | 32 | 21/32 (66%) | **661** | 1032 | 84 | 53 | 54 | 0 | 21 | `audio`, `isolation`, `live_catalog`, `ui_bridge`, `vfs` |
| `ark.catalog` | `live_catalog` | 57 | 33/57 (58%) | **617** | 943 | 82 | 53 | 41 | 0 | 18 | `catalog`, `isolation`, `live_catalog`, `ui_bridge` |
| `ark.input_pipeline` | `input_pipeline` | 14 | 0/14 (0%) | **530** | 2361 | 82 | 21 | 12 | 0 | 22 | `input_pipeline`, `note_pipeline`, `touch` |
| `ark.ui` | `ui_tree` | 95 | 63/95 (66%) | **498** | 2432 | 57 | 55 | 17 | 0 | 24 | `native_menu`, `touch`, `ui_bridge` |
| `ark.reflect` | `reflect` | 5 | 0/5 (0%) | **442** | 442 | 55 | 52 | 12 | 0 | 15 | `isolation`, `ui_bridge` |
| `ark.fx` | `ui_tree` | 11 | 5/11 (45%) | **393** | 393 | 47 | 53 | 4 | 0 | 14 | `touch`, `ui_bridge` |
| `ark.ui.tree` | `ui_tree` | 26 | 3/26 (12%) | **388** | 388 | 47 | 52 | 4 | 0 | 13 | `ui_bridge` |
| `ark.ui.csb` | `ui_tree` | 4 | 1/4 (25%) | **388** | 388 | 47 | 52 | 4 | 0 | 13 | `ui_bridge` |
| `ark.chart_pipeline` | `chart_pipeline` | 13 | 2/13 (15%) | **354** | 611 | 37 | 11 | 27 | 3 | 11 | `chart_pipeline` |
| `ark.notes` | `gameplay` | 5 | 0/5 (0%) | **284** | 338 | 36 | 17 | 7 | 0 | 21 | `note_pipeline`, `registry` |
| `ark.webview` | `webview` | 14 | 11/14 (79%) | **272** | 2432 | 23 | 21 | 28 | 0 | 14 | `native_menu`, `platform_bridge`, `scene_lifecycle`, `storage`, `webview` |
| `ark.vfs` | `core` | 16 | 7/16 (44%) | **176** | 556 | 18 | 3 | 25 | 0 | 6 | `data`, `isolation`, `platform_bridge`, `scene_lifecycle`, `storage`, `vfs` |
| `ark.object` | `chart_pipeline` | 8 | 0/8 (0%) | **175** | 943 | 27 | 1 | 29 | 0 | 3 | `catalog`, `live_catalog` |
| `ark.settings` | `ui_tree` | 30 | 13/30 (43%) | **153** | 2432 | 13 | 18 | 14 | 0 | 10 | `native_menu`, `storage` |
| `ark.unlocks` | `chart_pipeline` | 6 | 0/6 (0%) | **99** | 385 | 17 | 0 | 8 | 0 | 2 | `catalog`, `isolation` |
| `ark.aff` | `chart_pipeline` | 2 | 1/2 (50%) | **99** | 385 | 17 | 0 | 8 | 0 | 2 | `catalog`, `isolation` |
| `ark.charts` | `chart_pipeline` | 1 | 0/1 (0%) | **99** | 385 | 17 | 0 | 8 | 0 | 2 | `catalog`, `isolation` |
| `ark.anomaly` | `gameplay` | 5 | 0/5 (0%) | **81** | 2359 | 6 | 6 | 21 | 0 | 6 | `anomaly`, `gfx` |
| `ark.partners` | `partners` | 42 | 30/42 (71%) | **72** | 2573 | 5 | 6 | 5 | 2 | 2 | `ark.partners` |
| `ark.gfx` | `graphics_media` | 21 | 0/21 (0%) | **69** | 2359 | 5 | 4 | 21 | 0 | 5 | `gfx` |
| `ark.story` | `story_vn` | 44 | 1/44 (2%) | **56** | 2519 | 3 | 8 | 0 | 1 | 2 | `ark.story` |
| `ark.platform` | `platform_bridge` | 35 | 30/35 (86%) | **56** | 56 | 8 | 0 | 10 | 0 | 2 | `isolation`, `platform_bridge`, `storage` |
| `ark.history` | `lua_services` | 10 | 5/10 (50%) | **56** | 56 | 8 | 0 | 10 | 0 | 2 | `isolation`, `storage` |
| `ark.profile` | `lua_services` | 4 | 0/4 (0%) | **56** | 56 | 8 | 0 | 10 | 0 | 2 | `isolation`, `storage` |
| `ark.parser` | `chart_pipeline` | 24 | 1/24 (4%) | **45** | 385 | 9 | 0 | 0 | 0 | 0 | `catalog` |
| `ark.net` | `net` | 22 | 0/22 (0%) | **27** | 72 | 5 | 0 | 2 | 0 | 0 | `net` |
| `ark.live_art` | `live_art` | 19 | 5/19 (26%) | **3** | 2465 | 0 | 1 | 1 | 0 | 0 | `ark.live_art` |
| `ark.storage` | `platform_bridge` | 16 | 13/16 (81%) | **2** | 56 | 0 | 0 | 2 | 0 | 0 | `storage` |
| `ark.i18n` | `i18n_theme` | 11 | 5/11 (45%) | **2** | 2373 | 0 | 0 | 0 | 0 | 0 | `i18n_theme` |
| `ark.theme` | `i18n_theme` | 10 | 2/10 (20%) | **2** | 2373 | 0 | 0 | 0 | 0 | 0 | `i18n_theme` |
| `ark.manager` | `core` | 34 | 22/34 (65%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `mod_discovery`, `safety` |
| `ark.modes` | `modes` | 33 | 6/33 (18%) | **0** | 2468 | 0 | 0 | 0 | 0 | 0 | `ark.modes` |
| `ark.replay` | `replay` | 30 | 8/30 (27%) | **0** | 2468 | 0 | 0 | 0 | 0 | 0 | `ark.replay` |
| `ark.ipc` | `lua_services` | 18 | 6/18 (33%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ipc` |
| `ark.world` | `story_vn` | 18 | 1/18 (6%) | **0** | 2573 | 0 | 0 | 0 | 0 | 0 | `ark.world` |
| `ark.registry` | `core` | 11 | 3/11 (27%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `registry` |
| `ark.hooks` | `core` | 10 | 1/10 (10%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `registry` |
| `ark.scenecontrol` | `scenecontrol` | 10 | 0/10 (0%) | **0** | 2333 | 0 | 0 | 0 | 0 | 0 | `ark.scenecontrol` |
| `ark.diagnostics` | `diagnostics` | 9 | 2/9 (22%) | **0** | 920 | 0 | 0 | 0 | 0 | 0 | `ark.diagnostics` |
| `ark.updater` | `updater` | 7 | 0/7 (0%) | **0** | 807 | 0 | 0 | 0 | 0 | 0 | `ark.updater` |
| `ark.events` | `core` | 6 | 6/6 (100%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |
| `ark` | `core` | 4 | 3/4 (75%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |
| `ark.json` | `core` | 3 | 3/3 (100%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |
| `ark.dispatch` | `core` | 2 | 2/2 (100%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |
| `ark.wasm` | `core` | 1 | 0/1 (0%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `wasm_host` |

## 4. C-ABI Tables (v2.0) Ranked by Binding Cost

| C-ABI Table | Header | Methods | Direct Cost | Transitive Cost | Offsets | VTables | Symbols | Patches | Churned | Backing Component(s) |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| `ark:song_select` | `ark_song_select_api.h` | 18 | **1693** | 2371 | 232 | 38 | 77 | 0 | 96 | `song_select`, `catalog`, `live_catalog`, `scene_lifecycle`, `gameplay`, `isolation`, `history` |
| `ark:gameplay` | `ark_gameplay_api.h` | 32 | **1607** | 2333 | 226 | 43 | 44 | 0 | 102 | `gameplay`, `telemetry`, `timing`, `note_pipeline`, `anomaly` |
| `ark:gameplay_visuals` | `ark_gameplay_visuals_api.h` | 10 | **1575** | 2329 | 224 | 34 | 58 | 0 | 92 | `gameplay`, `timing`, `audio`, `isolation` |
| `ark:geometry` | `ark_geometry_api.h` | 21 | **1572** | 2329 | 207 | 35 | 60 | 3 | 93 | `gameplay`, `chart_pipeline` |
| `ark:timing` | `ark_timing_api.h` | 12 | **1521** | 2329 | 216 | 34 | 50 | 0 | 90 | `timing`, `gameplay`, `audio` |
| `ark:ui_tree` | `ark_ui_tree_api.h` | 80 | **605** | 2432 | 66 | 57 | 29 | 0 | 27 | `ui_bridge`, `native_menu`, `scene_lifecycle` |
| `ark:note_group_render` | `ark_note_group_render_api.h` | 8 | **594** | 611 | 70 | 18 | 40 | 3 | 27 | `note_pipeline`, `chart_pipeline`, `isolation` |
| `ark:scene` | `ark_scene_api.h` | 12 | **500** | 500 | 56 | 55 | 16 | 0 | 17 | `scene_lifecycle`, `ui_bridge` |
| `ark:chart_pipeline` | `ark_chart_pipeline_api.h` | 24 | **369** | 611 | 40 | 11 | 27 | 3 | 11 | `chart_pipeline`, `catalog` |
| `ark:input_pipeline` | `ark_input_pipeline_api.h` | 20 | **249** | 2361 | 46 | 4 | 8 | 0 | 1 | `input_pipeline`, `touch` |
| `ark:live_catalog` | `ark_live_catalog_api.h` | 28 | **175** | 943 | 27 | 1 | 29 | 0 | 3 | `live_catalog`, `catalog` |
| `ark:runtime_services` | `ark_runtime_services_api.h` | 68 | **141** | 791 | 21 | 0 | 15 | 0 | 3 | `c_abi_bridge`, `storage`, `registry`, `audio`, `catalog`, `vfs` |
| `ark:lifecycle` | `ark_host_lifecycle_api.h` | 9 | **121** | 501 | 10 | 3 | 15 | 0 | 4 | `ark_loader`, `scene_lifecycle`, `director_tick` |
| `ark:audio` | `ark_audio_api.h` | 16 | **94** | 531 | 12 | 0 | 13 | 0 | 3 | `audio` |
| `ark:partners` | `ark_partner_api.h` | 38 | **72** | 2573 | 5 | 6 | 5 | 2 | 2 | `ark.partners` |
| `ark:graphics_media` | `ark_graphics_media_api.h` | 25 | **69** | 2359 | 5 | 4 | 21 | 0 | 5 | `gfx` |
| `ark:story_vn` | `ark_story_vn_api.h` | 12 | **56** | 2519 | 3 | 8 | 0 | 1 | 2 | `ark.story` |
| `ark:net` | `ark_net_api.h` | 12 | **27** | 72 | 5 | 0 | 2 | 0 | 0 | `net` |
| `ark:live_art` | `ark_live_art_api.h` | 22 | **3** | 2465 | 0 | 1 | 1 | 0 | 0 | `ark.live_art` |
| `ark:platform_bridge` | `ark_platform_bridge_api.h` | 28 | **2** | 56 | 0 | 0 | 2 | 0 | 0 | `platform_bridge`, `storage` |
| `ark:i18n_theme` | `ark_i18n_theme_api.h` | 11 | **2** | 2373 | 0 | 0 | 0 | 0 | 0 | `i18n_theme` |
| `ark_api.h` | `ark_api.h` | 30 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |
| `ark:lua_bridge` | `ark_host_lua_bridge_api.h` | 19 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader`, `script_host` |
| `ark:replay` | `ark_replay_api.h` | 18 | **0** | 2468 | 0 | 0 | 0 | 0 | 0 | `ark.replay` |
| `ark:hook` | `ark_host_hook_api.h` | 16 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader`, `registry` |
| `ark:modes` | `ark_modes_api.h` | 16 | **0** | 2468 | 0 | 0 | 0 | 0 | 0 | `ark.modes` |
| `ark:json` | `ark_host_json_api.h` | 12 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |
| `ark:webview` | `ark_webview_api.h` | 12 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `webview` |
| `ark:scenecontrol` | `ark_scenecontrol_api.h` | 11 | **0** | 2333 | 0 | 0 | 0 | 0 | 0 | `ark.scenecontrol` |
| `ark:vfs` | `ark_host_vfs_api.h` | 11 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader`, `vfs` |
| `ark:diagnostics` | `ark_diagnostics_api.h` | 9 | **0** | 920 | 0 | 0 | 0 | 0 | 0 | `ark.diagnostics` |
| `ark:binding` | `ark_host_binding_api.h` | 8 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |
| `ark:capabilities` | `ark_capabilities_api.h` | 8 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |
| `ark:updater` | `ark_updater_api.h` | 7 | **0** | 807 | 0 | 0 | 0 | 0 | 0 | `ark.updater` |
| `ark:binding_meta` | `ark_host_binding_meta_api.h` | 2 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |

## 5. Struct-Offset Concentration & Reduction Targets (Inputs for M12.6 & M12.10)

### 5.1 Struct-Offset Groups by Empirical Churn & Size

| Profile Offset Group | Total Keys | Cross-Version Churned | Attributed to Runtime/Ext |
| :--- | ---: | ---: | ---: |
| `GameplaySeams` | 214 | **116** | 179/214 |
| `CocosCameraOffsets` | 13 | **13** | 13/13 |
| `CocosWidgetSlots` | 12 | **12** | 10/12 |
| `NativeMenuOffsets` | 5 | **5** | 5/5 |
| `LiveCatalogOffsets` | 28 | **4** | 19/28 |
| `OnlineIsolationSignatures` | 9 | **4** | 6/9 |
| `CocosDrawNodeOffsets` | 4 | **4** | 4/4 |
| `CustomSceneFactorySignatures` | 4 | **4** | 4/4 |
| `GraphicsMediaSignatures` | 4 | **4** | 2/4 |
| `AudioManagerOffsets` | 5 | **3** | 5/5 |
| `ChartCompilationSignatures` | 6 | **2** | 6/6 |
| `SongSelectSeams` | 4 | **2** | 4/4 |
| `StorySeams` | 3 | **2** | 1/3 |
| `GameplayTimelineOffsets` | 8 | **1** | 6/8 |
| `GLViewImplSlots` | 1 | **1** | 0/1 |
| `CocosNodeOffsets` | 29 | **0** | 24/29 |
| `GLViewOffsets` | 11 | **0** | 11/11 |
| `CommunityMode` | 9 | **0** | 5/9 |
| `FmodProviderBgmAbi` | 8 | **0** | 7/8 |
| `DirectorOffsets` | 7 | **0** | 7/7 |
| `AdvancedInputSignatures` | 5 | **0** | 5/5 |
| `HttpClientOffsets` | 5 | **0** | 5/5 |
| `StoryVnCommandSeams` | 2 | **0** | 2/2 |
| `CocosNodeSlots` | 1 | **0** | 0/1 |

### 5.2 Raw Struct Offsets With Paired Virtual Getters (Candidate VCall Conversions)

| Raw `struct_offset` Key | Paired `vtable_slot` Getter | Direct Consumers | Churn |
| :--- | :--- | :--- | ---: |
| `CocosNodeOffsets.Rotation3D` | `CocosNodeSlots.GetRotation3D` | `gameplay`, `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.ScaleX` | `CocosNodeSlots.GetScaleX` | `native_menu`, `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.ScaleY` | `CocosNodeSlots.GetScaleY` | `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.ScaleZ` | `CocosNodeSlots.GetScaleZ` | `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.Position` | `CocosNodeSlots.GetPositionX` | `chart_pipeline`, `gameplay`, `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.SkewX` | `CocosNodeSlots.GetSkewX` | `ui_bridge` | 0 |
| `CocosNodeOffsets.SkewY` | `CocosNodeSlots.GetSkewY` | `ui_bridge` | 0 |
| `CocosNodeOffsets.ChildrenPtr` | `CocosNodeSlots.GetChildren` | `gameplay`, `ui_bridge` | 0 |
| `CocosNodeOffsets.Parent` | `CocosNodeSlots.GetParent` | `native_menu`, `ui_bridge` | 0 |
| `CocosNodeOffsets.Tag` | `CocosNodeSlots.GetTag` | `ui_bridge` | 0 |
| `CocosNodeOffsets.Name` | `CocosNodeSlots.GetName` | `ui_bridge` | 0 |
| `CocosNodeOffsets.Visible` | `CocosNodeSlots.IsVisible` | `chart_pipeline`, `gameplay`, `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.IgnoreAnchorPoint` | `CocosNodeSlots.IsIgnoreAnchor` | *(0 direct runtime consumers)* | 0 |
| `CocosNodeOffsets.DisplayedOpacity` | `CocosNodeSlots.GetDisplayedOpacity` | `note_pipeline` | 0 |
| `CocosNodeOffsets.RealOpacity` | `CocosNodeSlots.GetOpacity` | `gameplay`, `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.DisplayedColor` | `CocosNodeSlots.GetDisplayedColor` | `note_pipeline` | 0 |
| `CocosNodeOffsets.RealColor` | `CocosNodeSlots.GetColor` | `chart_pipeline`, `gameplay`, `ui_bridge` | 0 |
| `CocosNodeOffsets.CascadeColor` | `CocosNodeSlots.IsCascadeColor` | *(0 direct runtime consumers)* | 0 |
| `CocosNodeOffsets.CascadeOpacity` | `CocosNodeSlots.IsCascadeOpacity` | `ui_bridge` | 0 |
| `GameplaySeams.GameSceneIsFinishedOffset` | `GameplaySeams.GameSceneIsFinishedSlot` | `gameplay` | 1 |
| `GameplaySeams.RenderNoteLogicNoteOffset` | `GameplaySeams.RenderNoteGetLogicNoteSlot` | `chart_pipeline`, `gameplay`, `note_pipeline` | 1 |

### 5.3 High-Cost / Low-Coverage Lua Namespaces (<25% Built-in/Example Coverage; Inputs for M12.10)

- `ark.song_select` (`lua_services`, 2/24 = 8% used, direct cost=**1699**, transitive=**2371**, offsets=235, churned=97)
- `ark.results` (`lua_services`, 1/5 = 20% used, direct cost=**1699**, transitive=**2371**, offsets=235, churned=97)
- `ark.input_pipeline` (`input_pipeline`, 0/14 = 0% used, direct cost=**530**, transitive=**2361**, offsets=82, churned=22)
- `ark.reflect` (`reflect`, 0/5 = 0% used, direct cost=**442**, transitive=**442**, offsets=55, churned=15)
- `ark.ui.tree` (`ui_tree`, 3/26 = 12% used, direct cost=**388**, transitive=**388**, offsets=47, churned=13)
- `ark.chart_pipeline` (`chart_pipeline`, 2/13 = 15% used, direct cost=**354**, transitive=**611**, offsets=37, churned=11)
- `ark.notes` (`gameplay`, 0/5 = 0% used, direct cost=**284**, transitive=**338**, offsets=36, churned=21)
- `ark.object` (`chart_pipeline`, 0/8 = 0% used, direct cost=**175**, transitive=**943**, offsets=27, churned=3)
- `ark.unlocks` (`chart_pipeline`, 0/6 = 0% used, direct cost=**99**, transitive=**385**, offsets=17, churned=2)
- `ark.charts` (`chart_pipeline`, 0/1 = 0% used, direct cost=**99**, transitive=**385**, offsets=17, churned=2)
- `ark.anomaly` (`gameplay`, 0/5 = 0% used, direct cost=**81**, transitive=**2359**, offsets=6, churned=6)
- `ark.gfx` (`graphics_media`, 0/21 = 0% used, direct cost=**69**, transitive=**2359**, offsets=5, churned=5)
- `ark.story` (`story_vn`, 1/44 = 2% used, direct cost=**56**, transitive=**2519**, offsets=3, churned=2)
- `ark.profile` (`lua_services`, 0/4 = 0% used, direct cost=**56**, transitive=**56**, offsets=8, churned=2)
- `ark.parser` (`chart_pipeline`, 1/24 = 4% used, direct cost=**45**, transitive=**385**, offsets=9, churned=0)
- `ark.net` (`net`, 0/22 = 0% used, direct cost=**27**, transitive=**72**, offsets=5, churned=0)
- `ark.theme` (`i18n_theme`, 2/10 = 20% used, direct cost=**2**, transitive=**2373**, offsets=0, churned=0)
- `ark.modes` (`modes`, 6/33 = 18% used, direct cost=**0**, transitive=**2468**, offsets=0, churned=0)
- `ark.world` (`story_vn`, 1/18 = 6% used, direct cost=**0**, transitive=**2573**, offsets=0, churned=0)
- `ark.scenecontrol` (`scenecontrol`, 0/10 = 0% used, direct cost=**0**, transitive=**2333**, offsets=0, churned=0)

### 5.4 Profile Offsets With Zero Direct Runtime/Extension Consumers (67)

> Offsets below are materialized in `ResolvedBindings` / typed Views or reserved for layout tests/diagnostics, without direct runtime service call sites (prime pruning candidates when trimming cross-version burden).

- **`CocosNodeOffsets`** (5): `AnchorInPoints`, `CascadeColor`, `IgnoreAnchorPoint`, `RefCount`, `UserObject`
- **`CocosNodeSlots`** (1): `SetContentSize`
- **`CocosWidgetSlots`** (2): `SwallowTouchesOffset`, `TouchEnabledOffset`
- **`CommunityMode`** (4): `CharacterCanUncapOffset`, `CharacterUncappedOffset`, `DifficultySongIdOffset`, `SongRemoteDownloadOffset`
- **`FmodProviderBgmAbi`** (1): `GetPositionCodeOff`
- **`GLViewImplSlots`** (1): `GetDesignResolutionSize`
- **`GameplaySeams`** (35): `ArcSegmentEndPositionOffset`, `ArcSegmentMeshVerticesOffset`, `GameModelDelegateOffset`, `GameSceneFlag344Offset`, `GameSceneFlag4B8Offset`, `GameSceneOverrideSpeedIntOffset`, `GameStateFinalScorePtrOffset`, `LogicArcArcTapsEndOffset` *(+27 more)*
- **`GameplayTimelineOffsets`** (2): `ClockReferenceOffset`, `GameSceneMidStartMsOffset`
- **`GraphicsMediaSignatures`** (2): `SpriteBlendFuncOffset`, `SpriteTextureOffset`
- **`LiveCatalogOffsets`** (9): `CellRatingClassOffset`, `DiffRatingClassOffset`, `FavoritesByIdTreeOffset`, `PacksByIdTreeOffset`, `PacksOrderVectorOffset`, `SongsByIdTreeOffset`, `SongsByIdxTreeOffset`, `TempCatalogueSize` *(+1 more)*
- **`OnlineIsolationSignatures`** (3): `ScoreManagerClearsVecOffset`, `ScoreManagerScoresVecOffset`, `ScoreManagerShadowSize`
- **`StorySeams`** (2): `VNSceneEntryPtrOffset`, `VNSceneScriptPtrOffset`
