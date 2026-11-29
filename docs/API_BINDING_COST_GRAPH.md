# ArkModLoader API → Binding Maintenance Cost Graph

> **AUTO-GENERATED — DO NOT HAND-EDIT.**
> Regenerate with `python tools/gen_api_binding_cost_graph.py`.
> Verified automatically by `python tools/check_generated_artifacts.py`.

## 1. Methodology & Binding Universe

- **Profiles Analyzed (3)**: `android-arm64-74c3213a` (6.x-baseline), `android-arm64-831159a0` (7.3.1), `android-arm64-bddf7389` (7.3.1c)
- **Cost Score Formula (per unique binding key)**:
  - Base weights: `code_patch=12`, `struct_offset=5`, `data_rva=4`, `vtable_slot=2`, `symbol=1`, `rtti=1`.
  - Empirical cross-version churn bonus (per structural value shift observed across verified profiles): `code_patch=+4`, `struct_offset=+3`, `vtable_slot=+2`.
- **Provenance Sources**: `module.yaml` / `extensions/*/mod.json` (`required_binding_keys` + DAG), `bindings/game/{targets.hpp,resolved_bindings.cpp,views/*.hpp}` (typed View method attribution), `sdk/idl/*.yaml` (44 Lua namespaces, 22 C-ABI headers), and `mods_builtin/` + `examples/` Lua call sites.

| Binding Category | Profile Universe | Structural Cross-Version Churn (6.x ↔ 7.3.1 ↔ 7.3.1c) |
| :--- | ---: | ---: |
| Verified Symbols (`symbols`) | 201 | *(RVA relocates every build; handled by `FunctionRelocator`)* |
| VTable Slots (`vtable_slots`) | 168 | **6** |
| Struct Offsets (`struct_offsets`) | 342 | **48** |
| Data RVAs (`data_rvas`) | 23 | *(RVA relocates every build)* |
| Code Patches (`code_patches`) | 4 | **3** |
| RTTI Targets (`rtti`) | 69 | 0 missing |

- **Lua API Coverage Snapshot**: **123/757** functions (16.2%) referenced across `mods_builtin/` + `examples/`; **11/44** Lua namespaces carry zero direct game-binary binding cost (pure host/infra services).

## 2. Runtime Modules & Standalone Extensions Ranked by Direct Binding Cost

| Component | Layer | Direct Cost | Transitive Cost | Symbols | VTables | Offsets | Data RVAs | Patches | RTTI | Churned Keys |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `gameplay` | `kernel` | **989** | 1612 | 32 | 22 | 166 | 0 | 0 | 8 | 25 |
| `ui_bridge` | `kernel` | **319** | 319 | 4 | 55 | 41 | 0 | 0 | 0 | 0 |
| `chart_pipeline` | `kernel` | **290** | 434 | 27 | 9 | 34 | 6 | 3 | 0 | 4 |
| `live_catalog` | `kernel` | **125** | 656 | 28 | 1 | 19 | 0 | 0 | 0 | 0 |
| `timing` | `kernel` | **124** | 819 | 4 | 1 | 23 | 0 | 0 | 0 | 1 |
| `native_menu` | `kernel` | **118** | 1685 | 14 | 18 | 12 | 2 | 0 | 0 | 0 |
| `note_pipeline` | `kernel` | **117** | 117 | 7 | 15 | 16 | 0 | 0 | 0 | 0 |
| `input_pipeline` | `kernel` | **112** | 1642 | 8 | 2 | 20 | 0 | 0 | 0 | 0 |
| `telemetry` | `kernel` | **90** | 409 | 2 | 2 | 16 | 0 | 0 | 1 | 1 |
| `scene_lifecycle` | `kernel` | **69** | 381 | 10 | 1 | 7 | 0 | 0 | 19 | 1 |
| `gfx` | `kernel` | **54** | 1650 | 21 | 4 | 5 | 0 | 0 | 0 | 0 |
| `touch` | `kernel` | **53** | 393 | 0 | 1 | 10 | 0 | 0 | 1 | 0 |
| `isolation` | `kernel` | **51** | 51 | 8 | 0 | 8 | 0 | 0 | 0 | 1 |
| `audio` | `kernel` | **50** | 415 | 0 | 0 | 10 | 0 | 0 | 0 | 0 |
| `ark.story` | `extension` | **48** | 1770 | 0 | 8 | 3 | 0 | 1 | 3 | 1 |
| `catalog` | `kernel` | **45** | 215 | 0 | 0 | 9 | 0 | 0 | 0 | 0 |
| `net` | `kernel` | **27** | 69 | 2 | 0 | 5 | 0 | 0 | 0 | 0 |
| `ark.partners` | `extension` | **15** | 1710 | 0 | 6 | 0 | 0 | 0 | 1 | 1 |
| `song_select` | `kernel` | **15** | 1621 | 1 | 0 | 2 | 0 | 0 | 4 | 0 |
| `anomaly` | `kernel` | **10** | 61 | 0 | 2 | 1 | 0 | 0 | 1 | 0 |
| `i18n_theme` | `kernel` | **2** | 1623 | 0 | 0 | 0 | 0 | 0 | 2 | 0 |
| `storage` | `kernel` | **2** | 2 | 2 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.live_art` | `extension` | **1** | 1724 | 1 | 0 | 0 | 0 | 0 | 0 | 0 |
| `director_tick` | `kernel` | **1** | 1 | 0 | 0 | 0 | 0 | 0 | 1 | 0 |
| `lifecycle_hooks` | `kernel` | **1** | 1 | 0 | 0 | 0 | 0 | 0 | 1 | 0 |
| `ark.modes` | `extension` | **0** | 1725 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.replay` | `extension` | **0** | 1725 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `ark.world` | `extension` | **0** | 1695 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `platform_bridge` | `kernel` | **0** | 51 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| `vfs` | `kernel` | **0** | 51 | 0 | 0 | 0 | 0 | 0 | 0 | 0 |

> Zero-binding pure-host components (9): `ark_loader`, `c_abi_bridge`, `data`, `host_base`, `ipc`, `mod_discovery`, `registry`, `safety`, `script_host`.

## 3. Lua SDK Namespaces Ranked by Binding Cost & Mod Coverage

| Lua Namespace | Domain | Functions | Used in Built-in/Examples | Direct Cost | Transitive Cost | Direct Offsets | Direct VTables | Direct Symbols | Direct Patches | Churned | Backing Component(s) |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| `ark.game` | `gameplay` | 70 | 14/70 (20%) | **1309** | 1612 | 210 | 62 | 46 | 0 | 27 | `catalog`, `gameplay`, `isolation`, `telemetry`, `timing`, `ui_bridge` |
| `ark.scenes` | `lua_services` | 12 | 1/12 (8%) | **1286** | 1621 | 202 | 63 | 43 | 0 | 26 | `catalog`, `gameplay`, `registry`, `scene_lifecycle`, `song_select`, `storage`, `telemetry`, `ui_bridge`, `vfs` |
| `ark.catalog` | `live_catalog` | 34 | 0/34 (0%) | **540** | 656 | 77 | 56 | 40 | 0 | 1 | `catalog`, `isolation`, `live_catalog`, `ui_bridge` |
| `ark.audio` | `lua_services` | 23 | 3/23 (13%) | **540** | 701 | 77 | 56 | 40 | 0 | 1 | `audio`, `isolation`, `live_catalog`, `ui_bridge`, `vfs` |
| `ark.ui` | `ui_tree` | 74 | 43/74 (58%) | **417** | 1685 | 55 | 58 | 17 | 0 | 0 | `native_menu`, `touch`, `ui_bridge` |
| `ark.song_select` | `lua_services` | 23 | 0/23 (0%) | **381** | 1621 | 52 | 55 | 7 | 0 | 0 | `catalog`, `song_select`, `storage`, `ui_bridge` |
| `ark.play` | `lua_services` | 6 | 0/6 (0%) | **381** | 1621 | 52 | 55 | 7 | 0 | 0 | `catalog`, `song_select`, `storage`, `ui_bridge` |
| `ark.results` | `lua_services` | 5 | 0/5 (0%) | **381** | 1621 | 52 | 55 | 7 | 0 | 0 | `catalog`, `song_select`, `storage`, `ui_bridge` |
| `ark.gfx` | `graphics_media` | 21 | 0/21 (0%) | **363** | 1650 | 46 | 56 | 21 | 0 | 0 | `gfx`, `ui_bridge` |
| `ark.fx` | `ui_tree` | 11 | 3/11 (27%) | **342** | 393 | 45 | 56 | 4 | 0 | 0 | `touch`, `ui_bridge` |
| `ark.ui.tree` | `ui_tree` | 26 | 0/26 (0%) | **319** | 319 | 41 | 55 | 4 | 0 | 0 | `ui_bridge` |
| `ark.ui.csb` | `ui_tree` | 4 | 0/4 (0%) | **319** | 319 | 41 | 55 | 4 | 0 | 0 | `ui_bridge` |
| `ark.chart_pipeline` | `chart_pipeline` | 13 | 0/13 (0%) | **290** | 434 | 34 | 9 | 27 | 3 | 4 | `chart_pipeline`, `registry` |
| `ark.input_pipeline` | `input_pipeline` | 14 | 0/14 (0%) | **279** | 1642 | 46 | 18 | 12 | 0 | 0 | `input_pipeline`, `note_pipeline`, `touch` |
| `ark.mod_settings` | `ui_tree` | 28 | 12/28 (43%) | **118** | 1685 | 12 | 18 | 14 | 0 | 0 | `native_menu`, `platform_bridge`, `storage` |
| `ark.settings` | `ui_tree` | 24 | 10/24 (42%) | **118** | 1685 | 12 | 18 | 14 | 0 | 0 | `native_menu`, `platform_bridge`, `storage` |
| `ark.notes` | `gameplay` | 5 | 0/5 (0%) | **117** | 117 | 16 | 15 | 7 | 0 | 0 | `note_pipeline`, `registry` |
| `ark.unlocks` | `chart_pipeline` | 5 | 0/5 (0%) | **96** | 215 | 17 | 0 | 8 | 0 | 1 | `catalog`, `isolation` |
| `ark.aff` | `chart_pipeline` | 2 | 1/2 (50%) | **96** | 215 | 17 | 0 | 8 | 0 | 1 | `catalog`, `isolation` |
| `ark.charts` | `chart_pipeline` | 1 | 0/1 (0%) | **96** | 215 | 17 | 0 | 8 | 0 | 1 | `catalog`, `isolation` |
| `ark.platform` | `platform_bridge` | 23 | 6/23 (26%) | **53** | 53 | 8 | 0 | 10 | 0 | 1 | `isolation`, `platform_bridge`, `storage` |
| `ark.vfs` | `core` | 13 | 4/13 (31%) | **51** | 51 | 8 | 0 | 8 | 0 | 1 | `data`, `isolation`, `vfs` |
| `ark.story` | `story_vn` | 44 | 0/44 (0%) | **48** | 1770 | 3 | 8 | 0 | 1 | 1 | `ark.story` |
| `ark.net` | `net` | 19 | 0/19 (0%) | **27** | 69 | 5 | 0 | 2 | 0 | 0 | `net` |
| `ark.partners` | `partners` | 15 | 0/15 (0%) | **15** | 1710 | 0 | 6 | 0 | 0 | 1 | `ark.partners` |
| `ark.anomaly` | `gameplay` | 5 | 0/5 (0%) | **10** | 61 | 1 | 2 | 0 | 0 | 0 | `anomaly` |
| `ark.storage` | `platform_bridge` | 15 | 4/15 (27%) | **2** | 2 | 0 | 0 | 2 | 0 | 0 | `storage` |
| `ark.i18n` | `i18n_theme` | 11 | 0/11 (0%) | **2** | 1623 | 0 | 0 | 0 | 0 | 0 | `i18n_theme` |
| `ark.theme` | `i18n_theme` | 9 | 0/9 (0%) | **2** | 1623 | 0 | 0 | 0 | 0 | 0 | `i18n_theme` |
| `ark.history` | `lua_services` | 8 | 0/8 (0%) | **2** | 2 | 0 | 0 | 2 | 0 | 0 | `storage` |
| `ark.profile` | `lua_services` | 4 | 0/4 (0%) | **2** | 2 | 0 | 0 | 2 | 0 | 0 | `storage` |
| `ark.anim` | `live_art` | 15 | 0/15 (0%) | **1** | 1724 | 0 | 0 | 1 | 0 | 0 | `ark.live_art` |
| `ark.live_art` | `live_art` | 15 | 0/15 (0%) | **1** | 1724 | 0 | 0 | 1 | 0 | 0 | `ark.live_art` |
| `ark.modes` | `modes` | 33 | 0/33 (0%) | **0** | 1725 | 0 | 0 | 0 | 0 | 0 | `ark.modes` |
| `ark.replay` | `replay` | 27 | 0/27 (0%) | **0** | 1725 | 0 | 0 | 0 | 0 | 0 | `ark.replay` |
| `ark.manager` | `core` | 24 | 13/24 (54%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `mod_discovery`, `safety` |
| `ark.ipc` | `lua_services` | 18 | 1/18 (6%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ipc` |
| `ark.world` | `story_vn` | 18 | 0/18 (0%) | **0** | 1695 | 0 | 0 | 0 | 0 | 0 | `ark.world` |
| `ark.hooks` | `core` | 10 | 0/10 (0%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `registry` |
| `ark.mods` | `core` | 9 | 0/9 (0%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `data`, `mod_discovery` |
| `ark.registry` | `core` | 9 | 0/9 (0%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `registry` |
| `ark.events` | `core` | 6 | 5/6 (83%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |
| `ark` | `core` | 4 | 3/4 (75%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |
| `ark.json` | `core` | 2 | 0/2 (0%) | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `script_host` |

## 4. C-ABI Tables (v2.0) Ranked by Binding Cost

| C-ABI Table | Header | Methods | Direct Cost | Transitive Cost | Offsets | VTables | Symbols | Patches | Churned | Backing Component(s) |
| :--- | :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :--- |
| `ark:geometry` | `ark_geometry_api.h` | 16 | **1173** | 1612 | 181 | 26 | 58 | 3 | 29 | `gameplay`, `chart_pipeline` |
| `ark:gameplay` | `ark_gameplay_api.h` | 25 | **1114** | 1622 | 183 | 35 | 42 | 0 | 26 | `gameplay`, `telemetry`, `timing`, `note_pipeline`, `anomaly` |
| `ark:ui_tree` | `ark_ui_tree_api.h` | 55 | **456** | 1685 | 57 | 58 | 25 | 0 | 1 | `ui_bridge`, `native_menu`, `scene_lifecycle` |
| `ark:chart_pipeline` | `ark_chart_pipeline_api.h` | 22 | **305** | 434 | 37 | 9 | 27 | 3 | 4 | `chart_pipeline`, `catalog` |
| `ark:live_catalog` | `ark_live_catalog_api.h` | 19 | **170** | 656 | 28 | 1 | 28 | 0 | 0 | `live_catalog`, `catalog` |
| `ark:input_pipeline` | `ark_input_pipeline_api.h` | 15 | **165** | 1642 | 30 | 3 | 8 | 0 | 0 | `input_pipeline`, `touch` |
| `ark:runtime_services` | `ark_runtime_services_api.h` | 48 | **97** | 515 | 19 | 0 | 2 | 0 | 0 | `c_abi_bridge`, `storage`, `registry`, `audio`, `catalog`, `vfs` |
| `ark:lifecycle` | `ark_host_lifecycle_api.h` | 7 | **70** | 382 | 7 | 1 | 10 | 0 | 1 | `ark_loader`, `scene_lifecycle`, `director_tick` |
| `ark:graphics_media` | `ark_graphics_media_api.h` | 25 | **54** | 1650 | 5 | 4 | 21 | 0 | 0 | `gfx` |
| `ark:story_vn` | `ark_story_vn_api.h` | 12 | **48** | 1770 | 3 | 8 | 0 | 1 | 1 | `ark.story` |
| `ark:partners` | `ark_partner_api.h` | 11 | **15** | 1710 | 0 | 6 | 0 | 0 | 1 | `ark.partners` |
| `ark:platform_bridge` | `ark_platform_bridge_api.h` | 17 | **2** | 53 | 0 | 0 | 2 | 0 | 0 | `platform_bridge`, `storage` |
| `ark:i18n_theme` | `ark_i18n_theme_api.h` | 11 | **2** | 1623 | 0 | 0 | 0 | 0 | 0 | `i18n_theme` |
| `ark:live_art` | `ark_live_art_api.h` | 11 | **1** | 1724 | 0 | 0 | 1 | 0 | 0 | `ark.live_art` |
| `ark:lua_bridge` | `ark_host_lua_bridge_api.h` | 19 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader`, `script_host` |
| `ark:replay` | `ark_replay_api.h` | 18 | **0** | 1725 | 0 | 0 | 0 | 0 | 0 | `ark.replay` |
| `ark_api.h` | `ark_api.h` | 18 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |
| `ark:hook` | `ark_host_hook_api.h` | 15 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader`, `registry` |
| `ark:modes` | `ark_modes_api.h` | 14 | **0** | 1725 | 0 | 0 | 0 | 0 | 0 | `ark.modes` |
| `ark:net` | `ark_net_api.h` | 12 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | — |
| `ark:vfs` | `ark_host_vfs_api.h` | 11 | **0** | 51 | 0 | 0 | 0 | 0 | 0 | `ark_loader`, `vfs` |
| `ark:capabilities` | `ark_capabilities_api.h` | 8 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |
| `ark:binding` | `ark_host_binding_api.h` | 7 | **0** | 0 | 0 | 0 | 0 | 0 | 0 | `ark_loader` |

## 5. Struct-Offset Concentration & Reduction Targets (Inputs for M12.6 & M12.10)

### 5.1 Struct-Offset Groups by Empirical Churn & Size

| Profile Offset Group | Total Keys | Cross-Version Churned | Attributed to Runtime/Ext |
| :--- | ---: | ---: | ---: |
| `GameplaySeams` | 185 | **44** | 160/185 |
| `SongSelectSeams` | 4 | **2** | 2/4 |
| `OnlineIsolationSignatures` | 9 | **1** | 6/9 |
| `CustomSceneFactorySignatures` | 2 | **1** | 2/2 |
| `LiveCatalogOffsets` | 28 | **0** | 19/28 |
| `CocosNodeOffsets` | 26 | **0** | 19/26 |
| `CocosWidgetSlots` | 12 | **0** | 10/12 |
| `GLViewOffsets` | 11 | **0** | 11/11 |
| `FmodProviderBgmAbi` | 8 | **0** | 7/8 |
| `GameplayTimelineOffsets` | 8 | **0** | 6/8 |
| `ChartCompilationSignatures` | 6 | **0** | 6/6 |
| `CocosCameraOffsets` | 6 | **0** | 6/6 |
| `DirectorOffsets` | 6 | **0** | 6/6 |
| `AdvancedInputSignatures` | 5 | **0** | 5/5 |
| `HttpClientOffsets` | 5 | **0** | 5/5 |
| `NativeMenuOffsets` | 5 | **0** | 5/5 |
| `CocosDrawNodeOffsets` | 4 | **0** | 4/4 |
| `AudioManagerOffsets` | 3 | **0** | 3/3 |
| `StorySeams` | 3 | **0** | 1/3 |
| `GraphicsMediaSignatures` | 2 | **0** | 2/2 |
| `StoryVnCommandSeams` | 2 | **0** | 2/2 |
| `CocosNodeSlots` | 1 | **0** | 0/1 |
| `GLViewImplSlots` | 1 | **0** | 0/1 |

### 5.2 Raw Struct Offsets With Paired Virtual Getters (Candidate VCall Conversions)

| Raw `struct_offset` Key | Paired `vtable_slot` Getter | Direct Consumers | Churn |
| :--- | :--- | :--- | ---: |
| `CocosNodeOffsets.Rotation3D` | `CocosNodeSlots.GetRotation3D` | `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.ScaleX` | `CocosNodeSlots.GetScaleX` | `native_menu`, `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.ScaleY` | `CocosNodeSlots.GetScaleY` | `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.ScaleZ` | `CocosNodeSlots.GetScaleZ` | `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.Position` | `CocosNodeSlots.GetPositionX` | `chart_pipeline`, `gameplay`, `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.SkewX` | `CocosNodeSlots.GetSkewX` | `ui_bridge` | 0 |
| `CocosNodeOffsets.SkewY` | `CocosNodeSlots.GetSkewY` | `ui_bridge` | 0 |
| `CocosNodeOffsets.ChildrenPtr` | `CocosNodeSlots.GetChildren` | `gameplay`, `ui_bridge` | 0 |
| `CocosNodeOffsets.Parent` | `CocosNodeSlots.GetParent` | `ui_bridge` | 0 |
| `CocosNodeOffsets.Tag` | `CocosNodeSlots.GetTag` | `ui_bridge` | 0 |
| `CocosNodeOffsets.Name` | `CocosNodeSlots.GetName` | `ui_bridge` | 0 |
| `CocosNodeOffsets.Visible` | `CocosNodeSlots.IsVisible` | `gameplay`, `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.IgnoreAnchorPoint` | `CocosNodeSlots.IsIgnoreAnchor` | *(0 direct runtime consumers)* | 0 |
| `CocosNodeOffsets.DisplayedOpacity` | `CocosNodeSlots.GetDisplayedOpacity` | *(0 direct runtime consumers)* | 0 |
| `CocosNodeOffsets.RealOpacity` | `CocosNodeSlots.GetOpacity` | `note_pipeline`, `ui_bridge` | 0 |
| `CocosNodeOffsets.DisplayedColor` | `CocosNodeSlots.GetDisplayedColor` | *(0 direct runtime consumers)* | 0 |
| `CocosNodeOffsets.RealColor` | `CocosNodeSlots.GetColor` | `chart_pipeline`, `gameplay`, `ui_bridge` | 0 |
| `CocosNodeOffsets.CascadeColor` | `CocosNodeSlots.IsCascadeColor` | *(0 direct runtime consumers)* | 0 |
| `CocosNodeOffsets.CascadeOpacity` | `CocosNodeSlots.IsCascadeOpacity` | *(0 direct runtime consumers)* | 0 |
| `GameplaySeams.GameSceneIsFinishedOffset` | `GameplaySeams.GameSceneIsFinishedSlot` | `gameplay` | 0 |
| `GameplaySeams.RenderNoteLogicNoteOffset` | `GameplaySeams.RenderNoteGetLogicNoteSlot` | `chart_pipeline`, `gameplay`, `note_pipeline` | 0 |

### 5.3 High-Cost / Low-Coverage Lua Namespaces (<25% Built-in/Example Coverage; Inputs for M12.10)

- `ark.game` (`gameplay`, 14/70 = 20% used, direct cost=**1309**, transitive=**1612**, offsets=210, churned=27)
- `ark.scenes` (`lua_services`, 1/12 = 8% used, direct cost=**1286**, transitive=**1621**, offsets=202, churned=26)
- `ark.catalog` (`live_catalog`, 0/34 = 0% used, direct cost=**540**, transitive=**656**, offsets=77, churned=1)
- `ark.audio` (`lua_services`, 3/23 = 13% used, direct cost=**540**, transitive=**701**, offsets=77, churned=1)
- `ark.song_select` (`lua_services`, 0/23 = 0% used, direct cost=**381**, transitive=**1621**, offsets=52, churned=0)
- `ark.play` (`lua_services`, 0/6 = 0% used, direct cost=**381**, transitive=**1621**, offsets=52, churned=0)
- `ark.results` (`lua_services`, 0/5 = 0% used, direct cost=**381**, transitive=**1621**, offsets=52, churned=0)
- `ark.gfx` (`graphics_media`, 0/21 = 0% used, direct cost=**363**, transitive=**1650**, offsets=46, churned=0)
- `ark.ui.tree` (`ui_tree`, 0/26 = 0% used, direct cost=**319**, transitive=**319**, offsets=41, churned=0)
- `ark.ui.csb` (`ui_tree`, 0/4 = 0% used, direct cost=**319**, transitive=**319**, offsets=41, churned=0)
- `ark.chart_pipeline` (`chart_pipeline`, 0/13 = 0% used, direct cost=**290**, transitive=**434**, offsets=34, churned=4)
- `ark.input_pipeline` (`input_pipeline`, 0/14 = 0% used, direct cost=**279**, transitive=**1642**, offsets=46, churned=0)
- `ark.notes` (`gameplay`, 0/5 = 0% used, direct cost=**117**, transitive=**117**, offsets=16, churned=0)
- `ark.unlocks` (`chart_pipeline`, 0/5 = 0% used, direct cost=**96**, transitive=**215**, offsets=17, churned=1)
- `ark.charts` (`chart_pipeline`, 0/1 = 0% used, direct cost=**96**, transitive=**215**, offsets=17, churned=1)
- `ark.story` (`story_vn`, 0/44 = 0% used, direct cost=**48**, transitive=**1770**, offsets=3, churned=1)
- `ark.net` (`net`, 0/19 = 0% used, direct cost=**27**, transitive=**69**, offsets=5, churned=0)
- `ark.partners` (`partners`, 0/15 = 0% used, direct cost=**15**, transitive=**1710**, offsets=0, churned=1)
- `ark.i18n` (`i18n_theme`, 0/11 = 0% used, direct cost=**2**, transitive=**1623**, offsets=0, churned=0)
- `ark.theme` (`i18n_theme`, 0/9 = 0% used, direct cost=**2**, transitive=**1623**, offsets=0, churned=0)
- `ark.anim` (`live_art`, 0/15 = 0% used, direct cost=**1**, transitive=**1724**, offsets=0, churned=0)
- `ark.live_art` (`live_art`, 0/15 = 0% used, direct cost=**1**, transitive=**1724**, offsets=0, churned=0)
- `ark.modes` (`modes`, 0/33 = 0% used, direct cost=**0**, transitive=**1725**, offsets=0, churned=0)
- `ark.replay` (`replay`, 0/27 = 0% used, direct cost=**0**, transitive=**1725**, offsets=0, churned=0)
- `ark.world` (`story_vn`, 0/18 = 0% used, direct cost=**0**, transitive=**1695**, offsets=0, churned=0)

### 5.4 Profile Offsets With Zero Direct Runtime/Extension Consumers (55)

> Offsets below are materialized in `ResolvedBindings` / typed Views or reserved for layout tests/diagnostics, without direct runtime service call sites (prime pruning candidates when trimming cross-version burden).

- **`CocosNodeOffsets`** (7): `AnchorInPoints`, `CascadeColor`, `CascadeOpacity`, `DisplayedColor`, `DisplayedOpacity`, `IgnoreAnchorPoint`, `RefCount`
- **`CocosNodeSlots`** (1): `SetContentSize`
- **`CocosWidgetSlots`** (2): `EnabledOffset`, `SwallowTouchesOffset`
- **`FmodProviderBgmAbi`** (1): `GetPositionCodeOff`
- **`GLViewImplSlots`** (1): `GetDesignResolutionSize`
- **`GameplaySeams`** (25): `GameModelDelegateOffset`, `GameSceneFlag344Offset`, `GameSceneFlag4B8Offset`, `GameSceneOverrideSpeedIntOffset`, `GameStateFinalScorePtrOffset`, `LogicArcArcTapsEndOffset`, `LogicArcColorOffset`, `LogicArcEndYFactorOffset` *(+17 more)*
- **`GameplayTimelineOffsets`** (2): `ClockReferenceOffset`, `GameSceneMidStartMsOffset`
- **`LiveCatalogOffsets`** (9): `CellRatingClassOffset`, `DiffRatingClassOffset`, `FavoritesByIdTreeOffset`, `PacksByIdTreeOffset`, `PacksOrderVectorOffset`, `SongsByIdxTreeOffset`, `SongsOrderVectorOffset`, `TempCatalogueSize` *(+1 more)*
- **`OnlineIsolationSignatures`** (3): `ScoreManagerClearsVecOffset`, `ScoreManagerScoresVecOffset`, `ScoreManagerShadowSize`
- **`SongSelectSeams`** (2): `SelectedDifficultyOffset`, `SelectedSongPtrOffset`
- **`StorySeams`** (2): `VNSceneEntryPtrOffset`, `VNSceneScriptPtrOffset`
