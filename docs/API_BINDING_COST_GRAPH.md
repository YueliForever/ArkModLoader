# ArkModLoader API → Binding Maintenance Cost Graph

> **AUTO-GENERATED — DO NOT HAND-EDIT.**
> Regenerate with `python tools/gen_api_binding_cost_graph.py`.
> Verified automatically by `python tools/check_generated_artifacts.py`.

## 1. Methodology & Binding Universe

- **Profiles Analyzed (5)**: `android-arm64-74c3213a` (6.15.0), `android-arm64-831159a0` (7.3.1), `android-arm64-bddf7389` (7.3.1c), `ios-arm64-c2e0da47` (6.15.0), `ios-arm64-e0598f23` (7.3.1)
- **Cost Score Formula (per unique binding key)**:
  - Base weights: `code_patch=12`, `struct_offset=5`, `data_rva=4`, `vtable_slot=2`, `symbol=1`, `rtti=1`.
  - Empirical cross-version churn bonus (per structural value shift observed across verified profiles): `code_patch=+4`, `struct_offset=+3`, `vtable_slot=+2`.
- **Provenance Sources**: `module.yaml` / `extensions/*/mod.json` (`required_binding_keys`, build links, Lua domain port providers), `bindings/generated/` and `bindings/game/views/` (typed View method attribution), `sdk/idl/*.yaml` (50 Lua namespaces, 37 C-ABI headers), and `mods_builtin/` + `examples/` Lua call sites.

| Binding Category | Profile Universe | Structural Cross-Version Churn (6.x ↔ 7.3.1 ↔ 7.3.1c) |
| :--- | ---: | ---: |
| Verified Symbols (`symbols`) | 299 | *(RVA relocates every build; handled by `FunctionRelocator`)* |
| VTable Slots (`vtable_slots`) | 189 | **12** |
| Struct Offsets (`struct_offsets`) | 423 | **197** |
| Data RVAs (`data_rvas`) | 23 | *(RVA relocates every build)* |
| Code Patches (`code_patches`) | 6 | **5** |
| RTTI Targets (`rtti`) | 81 | 0 missing |

- **Lua API Coverage Snapshot**: **378/960** functions (39.4%) referenced across `mods_builtin/` + `examples/`; **15/50** Lua namespaces carry zero direct game-binary binding cost (pure host/infra services).

## 2. Runtime Modules & Standalone Extensions Ranked by Direct Binding Cost

| Component | Layer | Direct Cost | Transitive Cost | Symbols | VTables | Offsets | Data RVAs | Patches | RTTI | Churned Keys |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `gameplay` | `kernel` | **1526** | 2510 | 34 | 46 | 213 | 0 | 0 | 8 | 98 |
| `ui_bridge` | `kernel` | **447** | 447 | 4 | 62 | 53 | 0 | 0 | 0 | 16 |
| `note_pipeline` | `kernel` | **419** | 473 | 7 | 20 | 60 | 0 | 0 | 0 | 24 |
| `chart_pipeline` | `kernel` | **384** | 714 | 27 | 12 | 42 | 6 | 3 | 0 | 12 |
| `input_pipeline` | `kernel` | **282** | 2549 | 17 | 4 | 46 | 0 | 0 | 0 | 9 |
| `native_menu` | `kernel` | **153** | 2613 | 14 | 18 | 13 | 2 | 0 | 0 | 10 |
| `timing` | `kernel` | **146** | 1224 | 4 | 1 | 25 | 0 | 0 | 0 | 5 |
| `live_catalog` | `kernel` | **130** | 1100 | 29 | 1 | 18 | 0 | 0 | 0 | 3 |
| `gfx` | `kernel` | **126** | 2555 | 22 | 22 | 8 | 0 | 0 | 0 | 7 |
| `scene_lifecycle` | `kernel` | **120** | 559 | 15 | 3 | 10 | 0 | 0 | 19 | 4 |
| `telemetry` | `kernel` | **96** | 96 | 2 | 2 | 16 | 0 | 0 | 1 | 3 |
| `audio` | `kernel` | **94** | 590 | 13 | 0 | 12 | 0 | 0 | 0 | 3 |
| `song_select` | `kernel` | **76** | 2552 | 1 | 1 | 9 | 0 | 0 | 4 | 4 |
| `ark.partners` | `extension` | **72** | 2773 | 5 | 6 | 5 | 0 | 2 | 0 | 2 |
| `touch` | `kernel` | **70** | 452 | 0 | 1 | 13 | 0 | 0 | 1 | 1 |
| `ark.story` | `extension` | **56** | 2719 | 0 | 8 | 3 | 0 | 1 | 3 | 2 |
| `isolation` | `kernel` | **54** | 54 | 8 | 0 | 8 | 0 | 0 | 0 | 2 |
| `catalog` | `kernel` | **45** | 490 | 0 | 0 | 9 | 0 | 0 | 0 | 0 |
| `net` | `kernel` | **27** | 72 | 2 | 0 | 5 | 0 | 0 | 0 | 0 |
| `anomaly` | `kernel` | **12** | 2514 | 0 | 2 | 1 | 0 | 0 | 0 | 1 |
| `ark.live_art` | `extension` | **3** | 2665 | 1 | 1 | 0 | 0 | 0 | 0 | 0 |
| `i18n_theme` | `kernel` | **2** | 2554 | 0 | 0 | 0 | 0 | 0 | 2 | 0 |
| `storage` | `kernel` | **2** | 56 | 2 | 0 | 0 | 0 | 0 | 0 | 0 |
| `director_tick` | `kernel` | **1** | 1 | 0 | 0 | 0 | 0 | 0 | 1 | 0 |
| `lifecycle_hooks` | `kernel` | **1** | 1 | 0 | 0 | 0 | 0 | 0 | 1 | 0 |
| `ark.world` | `extension` | **0** | 2773 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.replay` | `extension` | **0** | 2701 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.scenecontrol` | `extension` | **0** | 2701 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.modes` | `extension` | **0** | 2656 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.diagnostics` | `extension` | **0** | 1077 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.updater` | `extension` | **0** | 964 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |

> Zero-binding pure-host components (13): `ark_loader`, `c_abi_bridge`, `data`, `host_base`, `ipc`, `mod_discovery`, `platform_bridge`, `registry`, `safety`, `script_host`, `vfs`, `wasm_host`, `webview`.

## 3. Lua SDK Namespaces Ranked by Binding Cost & Mod Coverage

| Lua Namespace | Domain | Functions | Used in Built-in/Examples | Direct Cost | Transitive Cost | Direct Offsets | Direct VTables | Direct Symbols | Direct Patches | Churned | Backing Component(s) |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| `ark.game` | `gameplay` | 88 | 31/88 (35%) | **2052** | 2510 | 282 | 79 | 53 | 0 | 128 | `catalog`, `gameplay`, `isolation`, `note_pipeline`, `telemetry`, `timing`, `ui_bridge` |
| `ark.scenes` | `lua_services` | 34 | 20/34 (59%) | **1945** | 2552 | 259 | 79 | 43 | 0 | 117 | `gameplay`, `registry`, `scene_lifecycle`, `song_select`, `ui_bridge`, `vfs` |
| `ark.song_select` | `lua_services` | 24 | 2/24 (8%) | **1862** | 2552 | 254 | 76 | 38 | 0 | 113 | `catalog`, `gameplay`, `song_select`, `storage`, `ui_bridge` |
| `ark.play` | `lua_services` | 10 | 6/10 (60%) | **1862** | 2552 | 254 | 76 | 38 | 0 | 113 | `catalog`, `gameplay`, `song_select`, `storage`, `ui_bridge` |
| `ark.results` | `lua_services` | 5 | 1/5 (20%) | **1862** | 2552 | 254 | 76 | 38 | 0 | 113 | `catalog`, `gameplay`, `song_select`, `storage`, `ui_bridge` |
| `ark.audio` | `lua_services` | 32 | 21/32 (66%) | **720** | 1189 | 90 | 63 | 54 | 0 | 24 | `audio`, `isolation`, `live_catalog`, `ui_bridge`, `vfs` |
| `ark.catalog` | `live_catalog` | 57 | 33/57 (58%) | **676** | 1100 | 88 | 63 | 41 | 0 | 21 | `catalog`, `isolation`, `live_catalog`, `ui_bridge` |
| `ark.input_pipeline` | `input_pipeline` | 14 | 0/14 (0%) | **656** | 2549 | 100 | 24 | 21 | 0 | 29 | `input_pipeline`, `note_pipeline`, `touch` |
| `ark.ui` | `ui_tree` | 95 | 63/95 (66%) | **557** | 2613 | 63 | 65 | 17 | 0 | 27 | `native_menu`, `touch`, `ui_bridge` |
| `ark.reflect` | `reflect` | 5 | 0/5 (0%) | **501** | 501 | 61 | 62 | 12 | 0 | 18 | `isolation`, `ui_bridge` |
| `ark.fx` | `ui_tree` | 11 | 5/11 (45%) | **452** | 452 | 53 | 63 | 4 | 0 | 17 | `touch`, `ui_bridge` |
| `ark.ui.tree` | `ui_tree` | 26 | 3/26 (12%) | **447** | 447 | 53 | 62 | 4 | 0 | 16 | `ui_bridge` |
| `ark.ui.csb` | `ui_tree` | 4 | 1/4 (25%) | **447** | 447 | 53 | 62 | 4 | 0 | 16 | `ui_bridge` |
| `ark.notes` | `gameplay` | 5 | 0/5 (0%) | **419** | 473 | 60 | 20 | 7 | 0 | 24 | `note_pipeline`, `registry` |
| `ark.chart_pipeline` | `chart_pipeline` | 13 | 2/13 (15%) | **384** | 714 | 42 | 12 | 27 | 3 | 12 | `chart_pipeline` |
| `ark.webview` | `webview` | 14 | 11/14 (79%) | **272** | 2613 | 23 | 21 | 28 | 0 | 14 | `native_menu`, `platform_bridge`, `scene_lifecycle`, `storage`, `webview` |
| `ark.vfs` | `core` | 16 | 7/16 (44%) | **176** | 615 | 18 | 3 | 25 | 0 | 6 | `data`, `isolation`, `platform_bridge`, `scene_lifecycle`, `storage`, `vfs` |
| `ark.object` | `chart_pipeline` | 8 | 0/8 (0%) | **175** | 1100 | 27 | 1 | 29 | 0 | 3 | `catalog`, `live_catalog` |
| `ark.settings` | `ui_tree` | 30 | 13/30 (43%) | **153** | 2613 | 13 | 18 | 14 | 0 | 10 | `native_menu`, `storage` |
| `ark.gfx` | `graphics_media` | 21 | 0/21 (0%) | **126** | 2555 | 8 | 22 | 22 | 0 | 7 | `gfx` |
| `ark.unlocks` | `chart_pipeline` | 6 | 0/6 (0%) | **99** | 490 | 17 | 0 | 8 | 0 | 2 | `catalog`, `isolation` |
| `ark.aff` | `chart_pipeline` | 2 | 1/2 (50%) | **99** | 490 | 17 | 0 | 8 | 0 | 2 | `catalog`, `isolation` |
| `ark.charts` | `chart_pipeline` | 1 | 0/1 (0%) | **99** | 490 | 17 | 0 | 8 | 0 | 2 | `catalog`, `isolation` |
| `ark.partners` | `partners` | 42 | 30/42 (71%) | **72** | 2773 | 5 | 6 | 5 | 2 | 2 | `ark.partners` |
| `ark.story` | `story_vn` | 44 | 1/44 (2%) | **56** | 2719 | 3 | 8 | 0 | 1 | 2 | `ark.story` |
| `ark.platform` | `platform_bridge` | 35 | 30/35 (86%) | **56** | 56 | 8 | 0 | 10 | 0 | 2 | `isolation`, `platform_bridge`, `storage` |
| `ark.history` | `lua_services` | 10 | 5/10 (50%) | **56** | 56 | 8 | 0 | 10 | 0 | 2 | `isolation`, `storage` |
| `ark.profile` | `lua_services` | 4 | 0/4 (0%) | **56** | 56 | 8 | 0 | 10 | 0 | 2 | `isolation`, `storage` |
| `ark.parser` | `chart_pipeline` | 24 | 1/24 (4%) | **45** | 490 | 9 | 0 | 0 | 0 | 0 | `catalog` |
| `ark.net` | `net` | 22 | 0/22 (0%) | **27** | 72 | 5 | 0 | 2 | 0 | 0 | `net` |
| `ark.anomaly` | `gameplay` | 5 | 0/5 (0%) | **12** | 2514 | 1 | 2 | 0 | 0 | 1 | `anomaly` |
| `ark.live_art` | `live_art` | 19 | 5/19 (26%) | **3** | 2665 | 0 | 1 | 1 | 0 | 0 | `ark.live_art` |
| `ark.storage` | `platform_bridge` | 16 | 13/16 (81%) | **2** | 56 | 0 | 0 | 2 | 0 | 0 | `storage` |
| `ark.i18n` | `i18n_theme` | 11 | 5/11 (45%) | **2** | 2554 | 0 | 0 | 0 | 0 | 0 | `i18n_theme` |
| `ark.theme` | `i18n_theme` | 10 | 2/10 (20%) | **2** | 2554 | 0 | 0 | 0 | 0 | 0 | `i18n_theme` |
| `ark.manager` | `core` | 34 | 22/34 (65%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `mod_discovery`, `safety` |
| `ark.modes` | `modes` | 33 | 6/33 (18%) | **0** | 2656 | 0 | 0 | 0 | 0 | 0 | `ark.modes` |
| `ark.replay` | `replay` | 30 | 8/30 (27%) | **0** | 2701 | 0 | 0 | 0 | 0 | 0 | `ark.replay` |
| `ark.ipc` | `lua_services` | 18 | 6/18 (33%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ipc` |
| `ark.world` | `story_vn` | 18 | 1/18 (6%) | **0** | 2773 | 0 | 0 | 0 | 0 | 0 | `ark.world` |
| `ark.registry` | `core` | 11 | 3/11 (27%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `registry` |
| `ark.scenecontrol` | `scenecontrol` | 11 | 3/11 (27%) | **0** | 2701 | 0 | 0 | 0 | 0 | 0 | `ark.scenecontrol` |
| `ark.hooks` | `core` | 10 | 1/10 (10%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `registry` |
| `ark.diagnostics` | `diagnostics` | 9 | 2/9 (22%) | **0** | 1077 | 0 | 0 | 0 | 0 | 0 | `ark.diagnostics` |
| `ark.updater` | `updater` | 7 | 0/7 (0%) | **0** | 964 | 0 | 0 | 0 | 0 | 0 | `ark.updater` |
| `ark.events` | `core` | 6 | 6/6 (100%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |
| `ark` | `core` | 4 | 3/4 (75%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |
| `ark.json` | `core` | 3 | 3/3 (100%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |
| `ark.dispatch` | `core` | 2 | 2/2 (100%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |
| `ark.wasm` | `core` | 1 | 0/1 (0%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `wasm_host` |

## 4. C-ABI Tables (v2.0) Ranked by Binding Cost

| C-ABI Table | Header | Methods | Direct Cost | Transitive Cost | Offsets | VTables | Symbols | Patches | Churned | Backing Component(s) |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| `ark:song_select` | `ark_song_select_api.h` | 18 | **1836** | 2552 | 248 | 50 | 77 | 0 | 109 | `song_select`, `catalog`, `live_catalog`, `scene_lifecycle`, `gameplay`, `isolation`, `history` |
| `ark:input_judge_ext` | `ark_input_judge_ext_api.h` | 10 | **1821** | 2549 | 237 | 49 | 83 | 3 | 109 | `input_pipeline`, `gameplay`, `telemetry`, `chart_pipeline`, `isolation` |
| `ark:gameplay` | `ark_gameplay_api.h` | 32 | **1753** | 2514 | 243 | 54 | 44 | 0 | 115 | `gameplay`, `telemetry`, `timing`, `note_pipeline`, `anomaly` |
| `ark:geometry` | `ark_geometry_api.h` | 21 | **1723** | 2510 | 224 | 47 | 60 | 3 | 107 | `gameplay`, `chart_pipeline` |
| `ark:gameplay_visuals` | `ark_gameplay_visuals_api.h` | 21 | **1718** | 2510 | 240 | 46 | 58 | 0 | 105 | `gameplay`, `timing`, `audio`, `isolation` |
| `ark:timing` | `ark_timing_api.h` | 12 | **1664** | 2510 | 232 | 46 | 50 | 0 | 103 | `timing`, `gameplay`, `audio` |
| `ark:note_group_render` | `ark_note_group_render_api.h` | 9 | **712** | 714 | 90 | 21 | 40 | 3 | 31 | `note_pipeline`, `chart_pipeline`, `isolation` |
| `ark:ui_tree` | `ark_ui_tree_api.h` | 80 | **664** | 2613 | 72 | 67 | 29 | 0 | 30 | `ui_bridge`, `native_menu`, `scene_lifecycle` |
| `ark:graphics_post` | `ark_graphics_post_api.h` | 29 | **571** | 2555 | 67 | 66 | 30 | 0 | 23 | `gfx`, `ui_bridge`, `isolation` |
| `ark:scene` | `ark_scene_api.h` | 12 | **559** | 559 | 62 | 65 | 16 | 0 | 20 | `scene_lifecycle`, `ui_bridge` |
| `ark:chart_pipeline` | `ark_chart_pipeline_api.h` | 29 | **438** | 714 | 50 | 12 | 35 | 3 | 14 | `chart_pipeline`, `catalog`, `isolation` |
| `ark:input_pipeline` | `ark_input_pipeline_api.h` | 20 | **352** | 2549 | 59 | 5 | 17 | 0 | 10 | `input_pipeline`, `touch` |
| `ark:live_catalog` | `ark_live_catalog_api.h` | 28 | **175** | 1100 | 27 | 1 | 29 | 0 | 3 | `live_catalog`, `catalog` |
| `ark:runtime_services` | `ark_runtime_services_api.h` | 68 | **141** | 948 | 21 | 0 | 15 | 0 | 3 | `c_abi_bridge`, `storage`, `registry`, `audio`, `catalog`, `vfs` |
| `ark:graphics_media` | `ark_graphics_media_api.h` | 25 | **126** | 2555 | 8 | 22 | 22 | 0 | 7 | `gfx` |
| `ark:lifecycle` | `ark_host_lifecycle_api.h` | 9 | **121** | 560 | 10 | 3 | 15 | 0 | 4 | `ark_loader`, `scene_lifecycle`, `director_tick` |
| `ark:audio` | `ark_audio_api.h` | 20 | **94** | 590 | 12 | 0 | 13 | 0 | 3 | `audio` |
| `ark:partners` | `ark_partner_api.h` | 38 | **72** | 2773 | 5 | 6 | 5 | 2 | 2 | `ark.partners` |
| `ark:story_vn` | `ark_story_vn_api.h` | 12 | **56** | 2719 | 3 | 8 | 0 | 1 | 2 | `ark.story` |
| `ark:net` | `ark_net_api.h` | 12 | **27** | 72 | 5 | 0 | 2 | 0 | 0 | `net` |
| `ark:live_art` | `ark_live_art_api.h` | 22 | **3** | 2665 | 0 | 1 | 1 | 0 | 0 | `ark.live_art` |
| `ark:platform_bridge` | `ark_platform_bridge_api.h` | 28 | **2** | 56 | 0 | 0 | 2 | 0 | 0 | `platform_bridge`, `storage` |
| `ark:i18n_theme` | `ark_i18n_theme_api.h` | 11 | **2** | 2554 | 0 | 0 | 0 | 0 | 0 | `i18n_theme` |
| `ark_api.h` | `ark_api.h` | 30 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |
| `ark:lua_bridge` | `ark_host_lua_bridge_api.h` | 19 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader`, `script_host` |
| `ark:replay` | `ark_replay_api.h` | 18 | **0** | 2701 | 0 | 0 | 0 | 0 | 0 | `ark.replay` |
| `ark:hook` | `ark_host_hook_api.h` | 16 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader`, `registry` |
| `ark:modes` | `ark_modes_api.h` | 16 | **0** | 2656 | 0 | 0 | 0 | 0 | 0 | `ark.modes` |
| `ark:json` | `ark_host_json_api.h` | 12 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |
| `ark:webview` | `ark_webview_api.h` | 12 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `webview` |
| `ark:scenecontrol` | `ark_scenecontrol_api.h` | 11 | **0** | 2701 | 0 | 0 | 0 | 0 | 0 | `ark.scenecontrol` |
| `ark:vfs` | `ark_host_vfs_api.h` | 11 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader`, `vfs` |
| `ark:diagnostics` | `ark_diagnostics_api.h` | 9 | **0** | 1077 | 0 | 0 | 0 | 0 | 0 | `ark.diagnostics` |
| `ark:binding` | `ark_host_binding_api.h` | 8 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |
| `ark:capabilities` | `ark_capabilities_api.h` | 8 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |
| `ark:updater` | `ark_updater_api.h` | 7 | **0** | 964 | 0 | 0 | 0 | 0 | 0 | `ark.updater` |
| `ark:binding_meta` | `ark_host_binding_meta_api.h` | 2 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |

## 5. Struct-Offset Concentration & Reduction Targets (Inputs for M12.6 & M12.10)

### 5.1 Struct-Offset Groups by Empirical Churn & Size

| Profile Offset Group | Total Keys | Cross-Version Churned | Attributed to Runtime/Ext |
| :--- | ---: | ---: | ---: |
| `GameplaySeams` | 228 | **129** | 195/228 |
| `CocosCameraOffsets` | 13 | **13** | 13/13 |
| `CocosWidgetSlots` | 12 | **12** | 10/12 |
| `GraphicsMediaSignatures` | 13 | **11** | 7/13 |
| `NativeMenuOffsets` | 5 | **5** | 5/5 |
| `LiveCatalogOffsets` | 28 | **4** | 19/28 |
| `OnlineIsolationSignatures` | 9 | **4** | 6/9 |
| `CocosDrawNodeOffsets` | 4 | **4** | 4/4 |
| `CustomSceneFactorySignatures` | 4 | **4** | 4/4 |
| `AudioManagerOffsets` | 5 | **3** | 5/5 |
| `ChartCompilationSignatures` | 6 | **2** | 6/6 |
| `SongSelectSeams` | 4 | **2** | 4/4 |
| `StorySeams` | 3 | **2** | 1/3 |
| `GameplayTimelineOffsets` | 8 | **1** | 6/8 |
| `GLViewImplSlots` | 1 | **1** | 0/1 |
| `CocosNodeOffsets` | 30 | **0** | 25/30 |
| `GLViewOffsets` | 11 | **0** | 11/11 |
| `CommunityMode` | 9 | **0** | 5/9 |
| `DirectorOffsets` | 9 | **0** | 9/9 |
| `FmodProviderBgmAbi` | 8 | **0** | 7/8 |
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
| `CocosNodeOffsets.ScaleZ` | `CocosNodeSlots.GetScaleZ` | `gameplay`, `note_pipeline`, `ui_bridge` | 0 |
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
| `CocosNodeOffsets.RealColor` | `CocosNodeSlots.GetColor` | `chart_pipeline`, `gameplay`, `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.CascadeColor` | `CocosNodeSlots.IsCascadeColor` | *(0 direct runtime consumers)* | 0 |
| `CocosNodeOffsets.CascadeOpacity` | `CocosNodeSlots.IsCascadeOpacity` | `gameplay`, `ui_bridge` | 0 |
| `GameplaySeams.GameSceneIsFinishedOffset` | `GameplaySeams.GameSceneIsFinishedSlot` | `gameplay` | 1 |
| `GameplaySeams.RenderNoteLogicNoteOffset` | `GameplaySeams.RenderNoteGetLogicNoteSlot` | `chart_pipeline`, `gameplay`, `input_pipeline`, `note_pipeline` | 1 |

### 5.3 High-Cost / Low-Coverage Lua Namespaces (<25% Built-in/Example Coverage; Inputs for M12.10)

- `ark.song_select` (`lua_services`, 2/24 = 8% used, direct cost=**1862**, transitive=**2552**, offsets=254, churned=113)
- `ark.results` (`lua_services`, 1/5 = 20% used, direct cost=**1862**, transitive=**2552**, offsets=254, churned=113)
- `ark.input_pipeline` (`input_pipeline`, 0/14 = 0% used, direct cost=**656**, transitive=**2549**, offsets=100, churned=29)
- `ark.reflect` (`reflect`, 0/5 = 0% used, direct cost=**501**, transitive=**501**, offsets=61, churned=18)
- `ark.ui.tree` (`ui_tree`, 3/26 = 12% used, direct cost=**447**, transitive=**447**, offsets=53, churned=16)
- `ark.notes` (`gameplay`, 0/5 = 0% used, direct cost=**419**, transitive=**473**, offsets=60, churned=24)
- `ark.chart_pipeline` (`chart_pipeline`, 2/13 = 15% used, direct cost=**384**, transitive=**714**, offsets=42, churned=12)
- `ark.object` (`chart_pipeline`, 0/8 = 0% used, direct cost=**175**, transitive=**1100**, offsets=27, churned=3)
- `ark.gfx` (`graphics_media`, 0/21 = 0% used, direct cost=**126**, transitive=**2555**, offsets=8, churned=7)
- `ark.unlocks` (`chart_pipeline`, 0/6 = 0% used, direct cost=**99**, transitive=**490**, offsets=17, churned=2)
- `ark.charts` (`chart_pipeline`, 0/1 = 0% used, direct cost=**99**, transitive=**490**, offsets=17, churned=2)
- `ark.story` (`story_vn`, 1/44 = 2% used, direct cost=**56**, transitive=**2719**, offsets=3, churned=2)
- `ark.profile` (`lua_services`, 0/4 = 0% used, direct cost=**56**, transitive=**56**, offsets=8, churned=2)
- `ark.parser` (`chart_pipeline`, 1/24 = 4% used, direct cost=**45**, transitive=**490**, offsets=9, churned=0)
- `ark.net` (`net`, 0/22 = 0% used, direct cost=**27**, transitive=**72**, offsets=5, churned=0)
- `ark.anomaly` (`gameplay`, 0/5 = 0% used, direct cost=**12**, transitive=**2514**, offsets=1, churned=1)
- `ark.theme` (`i18n_theme`, 2/10 = 20% used, direct cost=**2**, transitive=**2554**, offsets=0, churned=0)
- `ark.modes` (`modes`, 6/33 = 18% used, direct cost=**0**, transitive=**2656**, offsets=0, churned=0)
- `ark.world` (`story_vn`, 1/18 = 6% used, direct cost=**0**, transitive=**2773**, offsets=0, churned=0)
- `ark.diagnostics` (`diagnostics`, 2/9 = 22% used, direct cost=**0**, transitive=**1077**, offsets=0, churned=0)

### 5.4 Profile Offsets With Zero Direct Runtime/Extension Consumers (69)

> Offsets below are materialized in `ResolvedBindings` / typed Views or reserved for layout tests/diagnostics, without direct runtime service call sites (prime pruning candidates when trimming cross-version burden).

- **`CocosNodeOffsets`** (5): `AnchorInPoints`, `CascadeColor`, `IgnoreAnchorPoint`, `RefCount`, `UserObject`
- **`CocosNodeSlots`** (1): `SetContentSize`
- **`CocosWidgetSlots`** (2): `SwallowTouchesOffset`, `TouchEnabledOffset`
- **`CommunityMode`** (4): `CharacterCanUncapOffset`, `CharacterUncappedOffset`, `DifficultySongIdOffset`, `SongRemoteDownloadOffset`
- **`FmodProviderBgmAbi`** (1): `GetPositionCodeOff`
- **`GLViewImplSlots`** (1): `GetDesignResolutionSize`
- **`GameplaySeams`** (33): `ArcSegmentEndPositionOffset`, `ArcSegmentMeshVerticesOffset`, `GameModelDelegateOffset`, `GameSceneFlag344Offset`, `GameSceneFlag4B8Offset`, `GameSceneOverrideSpeedIntOffset`, `GameStateFinalScorePtrOffset`, `LogicArcArcTapsEndOffset` *(+25 more)*
- **`GameplayTimelineOffsets`** (2): `ClockReferenceOffset`, `GameSceneMidStartMsOffset`
- **`GraphicsMediaSignatures`** (6): `ClippingStencilOffset`, `SpriteFlippedXOffset`, `SpriteFlippedYOffset`, `SpriteOpacityModifyRgbOffset`, `VideoLayerAllocSize`, `VideoLayerAvPlayerOffset`
- **`LiveCatalogOffsets`** (9): `CellRatingClassOffset`, `DiffRatingClassOffset`, `FavoritesByIdTreeOffset`, `PacksByIdTreeOffset`, `PacksOrderVectorOffset`, `SongsByIdTreeOffset`, `SongsByIdxTreeOffset`, `TempCatalogueSize` *(+1 more)*
- **`OnlineIsolationSignatures`** (3): `ScoreManagerClearsVecOffset`, `ScoreManagerScoresVecOffset`, `ScoreManagerShadowSize`
- **`StorySeams`** (2): `VNSceneEntryPtrOffset`, `VNSceneScriptPtrOffset`
