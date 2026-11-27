# ADR-003: Lua SDK API Stability Tiers, Experimental Opt-In & Deprecation Policy

- **Status**: **Accepted & Enforced at `M8.7`**
- **Date**: 2026-11-25
- **Related**: [`Dev.md`](../../Dev.md), [`ADR-001`](ADR-001-lua-isolation-and-hot-reload.md), [`ADR-002`](ADR-002-c-abi-v1-stability.md), [`runtime/host/base/include/host/lua_binding_registrar.hpp`](../../runtime/host/base/include/host/lua_binding_registrar.hpp), [`sdk/idl/manifest.yaml`](../../sdk/idl/manifest.yaml), [`docs/API_REFERENCE.md`](../API_REFERENCE.md)

## 1. Context

ArkModLoader exposes 669 Lua SDK functions across 44 namespaces alongside its frozen v1.0 C-ABI (`ADR-002`). Prior to `M8.7`, every Lua function carried only a `since` version string with no stability classification — implying all 669 APIs were equally permanent, making it impossible to evolve nascent subsystems (such as the pre-JSON-RPC `ark.ipc` bridge or raw native `.csb` hooks) or retire legacy aliases (`ark.anim` → `ark.live_art`) cleanly.

## 2. Decision: Three Stability Tiers (`LuaApiStability`)

Every Lua API declared in `sdk/idl/*.yaml` and `LuaFunctionSpec` / `LuaNamespaceSpec` belongs to exactly one stability tier, enforced 1:1 between C++ bindings and `sdk/idl/*.yaml` by Tier-1 CI (`tools/sdk_idl.py --check`):

| Tier | Enum Value | Compatibility Guarantee | Runtime Behavior | Tooling / IDE Surface |
| :--- | :--- | :--- | :--- | :--- |
| **`stable`** | `LuaApiStability::Stable` | Guaranteed backward-compatible for the entire `loader_api` major series (`^1.0.0`). Additive parameters/return fields only. | Zero-overhead direct C closure (unless `auto_gate_capability` is set). Always permitted. | Default in `ark.meta.lua` & `API_REFERENCE.md`. |
| **`experimental`** | `LuaApiStability::Experimental` | May change signatures, semantics, or be removed in any `1.x` minor release without a major bump. | **Gated for Manifest v2 mods targeting frozen `1.x`**: returns `(nil, "experimental API '...' requires '\"experimental_apis\": true' in mod.json (ADR-003)")` unless the mod explicitly opts in via `"experimental_apis": true` in `mod.json` (or targets pre-1.0 `0.x` / legacy Manifest v1). `ModResolver::resolve()` emits a non-blocking warning in `LoadPlan::warnings` when opting in on `v1.x`. | Marked `[stability=experimental, ...]` in `ark.meta.lua`, `API_REFERENCE.md`, and `ark.registry.api_metadata()`. |
| **`deprecated`** | `LuaApiStability::Deprecated` | Retained for backward compatibility throughout the current `1.x` major series; eligible for removal no earlier than `loader_api` `2.0.0`. | **Always executes** (never breaks `1.x` mods), emitting a **one-time-per-`(mod_id, api)`** `ARK_LOG_WARN` diagnostic on first invocation. | Emits `---@deprecated` annotation in `sdk/lua_meta/ark.meta.lua` for instant VS Code / LuaLS strikethrough diagnostics. |

## 3. Manifest v2 & `loader_api` Integration

In `mod.json` (`"manifest_version": 2`):

```json
{
  "manifest_version": 2,
  "id": "example.editor_bridge",
  "version": "1.0.0",
  "loader_api": "^1.0.0",
  "experimental_apis": true,
  "permissions": ["local_ipc"]
}
```

- `ModScanner` strictly validates `"experimental_apis"` as a boolean in Manifest v2.
- `ModManifest::allows_experimental_apis()` evaluates to `true` if and only if:
  1. `manifest_version < 2` (legacy v1 backward compatibility), **or**
  2. `experimental_apis == true`, **or**
  3. `loader_api_range` explicitly constrains to pre-1.0 (`0.x`, e.g. `^0.6.0` or `>=0.5.0 <1.0.0`).
- `HotReloadManager` propagates `mod.allows_experimental_apis()` to `IScriptEngine::set_mod_experimental_apis()` before loading or hot-reloading every mod.
- Runtime reflection: `ark.registry.api_metadata([namespace], [stability])` exposes `"stability"` on every record and supports filtering by `"stable"`, `"experimental"`, or `"deprecated"`.

## 4. Classifications (`M8.7` Baseline & `M12.10` Pre-Ecosystem Tightening)

- **Initial (`M8.7`)**:
  - **`experimental` (14 functions)**: `ark.ipc.*` (10, expanded to 18 in `M8.10`/`M9.10`), `ark.ui.csb.*` (4).
  - **`deprecated` (15 functions)**: `ark.anim.*` (15, legacy alias for `ark.live_art.*`; retained throughout `1.x` with one-time deprecation warnings).
- **Pre-Ecosystem Cost-Driven Tightening (`M12.10`, guided by [`docs/API_BINDING_COST_GRAPH.md`](../API_BINDING_COST_GRAPH.md))**:
  - Prior to public third-party `1.x` GA, 62 high-binding-cost / zero-mod-coverage internal hook, native shader, and Cocos widget-surgery APIs were fenced into **`experimental`** so the frozen `stable` commitment focuses on empirically verified, mod-tested surfaces:
    - `ark.chart_pipeline` (9): `set_extended_ast_mode`, `set_authored_arctap_spans`, `register_directive`, `on_timinggroup_attrs`, `on_chart_build`, `on_aff_preprocess`, `sky_ranges`, `parse_timinggroup_attrs`, `unregister`
    - `ark.input_pipeline` (6): `register_gesture_rule`, `register_dynamic_area`, `set_arctap_horizontal_span`, `on_touch_move`, `get_active_fingers`, `on_continuous_tick`
    - `ark.ui.tree` (17): `reparent`, `clone_widget`, `on_widget_click`, `create_layout`, `create_clipping_node`, `create_scale9_sprite`, `set_name`, `set_tag`, `set_skew`, `set_cascade_color`, `remove_all_children`, `set_widget_enabled`, `set_widget_touch_enabled`, `set_widget_swallow_touches`, `set_layout_clipping`, `set_layout_type`, `force_do_layout`
    - `ark.gfx` (10): `compile_shader`, `compile_shader_file`, `apply_node_shader`, `apply_screen_shader`, `clear_screen_shader`, `set_shader_float`, `set_shader_vec2`, `set_shader_vec4`, `set_shader_texture`, `play_video`
    - `ark.catalog` (7): `check_official_collisions`, `on_custom_favorite`, `unregister_custom_favorite`, `on_custom_cell_update`, `unregister_custom_cell_update`, `on_collision_notice`, `unregister_collision_notice`
    - `ark.results` (5): `is_active`, `get_last_run`, `retry`, `set_return_route`, `get_return_route`
    - `ark.partners` (8): `register_override`, `unregister_override`, `register_custom`, `unregister_custom`, `list_custom`, `get_custom`, `select_custom`, `get_selected_custom`
  - **Resulting Tier Distribution (682 total)**: **`stable`: 583 (85.5%)**, **`experimental`: 84 (12.3%)**, **`deprecated`: 15 (2.2%)**.

## 5. Lifecycle Transition Rules

- **Promotion (`experimental` → `stable`)**: Allowed in any `1.x` minor release once the contract stabilizes and gains live mod/test coverage; never breaks opting-in mods.
- **Deprecation (`stable` → `deprecated`)**: Allowed in any `1.x` minor release with a documented replacement in `doc`; runtime stays functional across `1.x`.
- **Removal (`deprecated` → removed)**: Allowed only on a major `loader_api` bump (`2.0.0`).
- **Demotion (`stable` → `experimental`)**: Forbidden once third-party `1.x` GA opens (the `M12.10` tightening above is the final pre-ecosystem classification pass).
