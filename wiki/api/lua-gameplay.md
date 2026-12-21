# Lua SDK：玩法、时间轴与输入

> 本文档由 `wiki/scripts/sync_api_docs.py` 从 `sdk/idl/*.yaml` 同步生成（当前版本为内部测试版，接口细节仍可能调整）。本页包含 **5 个命名空间 / 122 个 Lua 函数**。

涵盖打歌实时遥测与时间轴控制（`ark.game`）、程序化启动游玩（`ark.play`）、独立结算场景（`ark.results`）、多点触控手势与动态判定区（`ark.input_pipeline`）以及 SpecialScene 异常演出钩子（`ark.anomaly`）。

## 本页命名空间速览

| 命名空间 | 函数数 | 引入版本 | 功能简介 |
| :--- | :---: | :---: | :--- |
| [`ark.game`](#arkgame) | 88 | `0.1` | Live GameScene state, telemetry, timeline seek/rewind, and 3D tracks |
| [`ark.play`](#arkplay) | 10 | `0.1` | Programmatic play launch, intro cutscene hooks, and result listeners |
| [`ark.results`](#arkresults) | 5 | `0.2` | Independent Results scene snapshot and return routing |
| [`ark.input_pipeline`](#arkinput_pipeline) | 14 | `0.5` | Multi-touch gesture recognizers and dynamic hitboxes |
| [`ark.anomaly`](#arkanomaly) | 5 | `0.1` | SpecialSceneModifier policies and timeline events |

## 常用代码示例

```lua
-- 监听逐音符实时判定与毫秒误差
ark.events.on_note_judged(function(ev, stats)
    ark.log("debug", string.format(
        "judge=%d delta=%.2fms combo=%d UR=%.2f",
        ev.judge_type, ev.delta_ms, stats.current_combo, stats.unstable_rate
    ))
end)

-- 离线模式下设置 0.8x 倍速并保持视觉流速不变
if ark.get_sandbox_mode() == "offline" and ark.game.timeline_ready() then
    ark.game.set_clock_rate(0.8)
    ark.game.set_preserve_scroll_speed(true)
end
```

---

## `ark.game`

Live GameScene state, telemetry, timeline seek/rewind, and 3D tracks *（引入版本：`0.1`，所属契约域：`gameplay`，共 88 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.game.is_active` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_time_ms` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_hp` | `() -> number` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_state` | `() -> ArkGameState` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.get_gameplay_snapshot` | - |
| `ark.game.set_hp` | `(hp: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.set_hp` | - |
| `ark.game.add_hp` | `(delta: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.end_game` | `(track_lost: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.end_game` | - |
| `ark.game.set_not_saved` | `(enabled: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Cannot release already latched run protection. |
| `ark.game.get_not_saved_state` | `(run_id?: integer) -> ArkNotSavedState` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Read-only. No automatic capability gate. Absent, zero and non-integer values select the current run. An unknown integer omits receipt. Top-level fields always describe current state. |
| `ark.game.get_ui_layer` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.get_ui_layer_handle` | Borrowed handle, zero if unavailable. |
| `ark.game.get_hp_bar` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.get_hp_bar_handle` | - |
| `ark.game.get_track_layer` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_track_camera_mask` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.register_track_lane` | `(track: ArkNode, id: string, spec: ArkTrackLaneSpec) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGeometryAPI.register_track_lane` | - |
| `ark.game.unregister_track_lane` | `(lane: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGeometryAPI.unregister_track_lane` | - |
| `ark.game.set_track_lane_mesh` | `(lane: integer, vertices: ArkTrackMeshVertex[]) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGeometryAPI.set_track_lane_mesh` | - |
| `ark.game.register_mesh_3d` | `(track: ArkNode, id: string) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_mesh_3d` | `(mesh: integer, vertices: ArkTrackMesh3DVertex[]) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.unregister_mesh_3d` | `(mesh: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.pick_track_lane` | `(x: number, y: number) -> ArkTrackHit?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGeometryAPI.pick_track_lane` | - |
| `ark.game.get_track_lane_quad` | `(lane: integer) -> ArkTrackVec3[]?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGeometryAPI.get_track_lane_quad` | - |
| `ark.game.read_track_touches` | `(after?: integer) -> ArkTrackTouch[]` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGeometryAPI.read_track_touches` | - |
| `ark.game.project_world_to_screen` | `(x: number, y: number, z: number) -> number, number, boolean, number` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGeometryAPI.project_world_to_screen` | - |
| `ark.game.get_active_notes` | `(past_ms?: integer, future_ms?: integer, include_judged?: boolean, include_screen_hitbox?: boolean) -> ArkActiveNote[]` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_scene` | `(root?: ArkNode) -> ArkGameScene?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.get_scene_handle` | Nil for an absent scene or mismatched root. |
| `ark.game.draw_hitboxes` | `(draw_node: ArkNode, past_ms?: integer, future_ms?: integer, line_width?: number, include_sky?: boolean) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.seek` | `(target_ms: integer, reset_notes?: boolean, reset_score?: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.seek_to_ms` | Bidirectional GameScene seek in chart ms. reset_notes defaults to true; reset_score defaults to false. |
| `ark.game.set_time_frozen` | `(frozen: boolean, frozen_ms?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.is_time_frozen` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_finish_suppressed` | `(suppressed: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.is_finish_suppressed` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_blank_sandbox` | `(enabled: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.is_blank_sandbox` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.exit_sandbox` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.spawn_sandbox` | `(options?: ArkSandboxOptions) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.has_pending_sandbox` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_side` | `(side: integer, track_texture?: string, background_texture?: string, root?: ArkNode) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_background` | `(texture_path: string, root?: ArkNode) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_metadata` | `(title?: string, artist?: string, difficulty_text?: string, jacket_path?: string, root?: ArkNode) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_chart_revision` | `(root?: ArkNode) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_chart_aff` | `(root?: ArkNode) -> string?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_chart_doc` | `(root?: ArkNode) -> ArkAffDocument?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.apply_chart_aff` | `(aff_text: string, opts?: ArkChartEditOptions) -> boolean, integer\|string` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.apply_chart_aff` | - |
| `ark.game.edit_chart` | `(ops: ArkChartMutationOp[], opts?: ArkChartEditOptions) -> boolean, integer\|string` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.add_note` | `(event: ArkAffEvent, opts?: ArkChartEditOptions) -> boolean, integer\|string` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.update_note` | `(index: integer, event: ArkAffEvent, opts?: ArkChartEditOptions) -> boolean, integer\|string` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.remove_note` | `(index: integer, opts?: ArkChartEditOptions) -> boolean, integer\|string` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_scroll_speed` | `(root?: ArkNode) -> number?, number?, number?, number?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_track_depth_at` | `(time_ms: integer, timing_group: integer, reference_ms: integer) -> number?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_scroll_speed` | `(speed: number, opts?: ArkChartEditOptions) -> boolean, integer\|string` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_bpm_base` | `(bpm?: number, opts?: ArkChartEditOptions) -> boolean, integer\|string` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.has_hot_rebuild` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.timeline_ready` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Timing availability only. Does not acquire control. |
| `ark.game.get_telemetry` | `() -> ArkTelemetry` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.set_clock_rate` | `(rate: number) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Finite rates clamp to 0.25 through 2.50. Bad argument types raise. Missing service, denial or joint control conflict returns false. |
| `ark.game.get_clock_rate` | `() -> number` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Logical chart multiplier, 1.0 without timing. Audio fallback can limit the effective rate. |
| `ark.game.set_preserve_scroll_speed` | `(enabled: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_preserve_scroll_speed` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | - |
| `ark.game.get_chart_time_ms` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Chart milliseconds from timing or gameplay, zero if neither exists. |
| `ark.game.set_note_hide_before_ms` | `(cutoff_ms?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Signed 32-bit chart ms. Omit to clear the lower cutoff. |
| `ark.game.seek_to` | `(target_ms: integer, with_audio?: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Signed 32-bit chart ms. Audio synchronization defaults to true. |
| `ark.game.restart_at` | `(target_ms: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Signed 32-bit chart ms. Acceptance is not confirmation of a new scene. |
| `ark.game.is_relaunching` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Polling state cannot confirm successful entry. |
| `ark.game.prepare_segment` | `(start_ms: integer, opts?: ArkSegmentOptions) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.prepare_segment` | Prepare a practice segment with real-time wall-clock lead-in, 6K enwiden freeze, in-place pre-A suppression, and optional strict_end_ms B cutoff |
| `ark.game.set_timing_policy` | `(opts: ArkTimingPatch) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.set_timing_policy` | Patch clock policy: sample_interval_ms (-1 auto, 0 every tick), deadband_ms, max_step_ms, hard_sync_ms, reject_drift_ms (0 disabled), sample_at_unity (read-only at 1x), scale_device_offset and smooth_audio_sync. |
| `ark.game.set_no_fail` | `(enabled: boolean) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.set_no_fail` | Override the active offline game's native No-Fail flag or restore its original value |
| `ark.game.is_no_fail` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.is_no_fail` | Read the active offline game's native No-Fail flag |
| `ark.game.quit_to_song_select` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.quit_to_song_select` | Exit an active offline game through the native quit route and latch NOT SAVED |
| `ark.game.set_judgement_suppressed` | `(enabled: boolean, opts?: ArkJudgementSuppressOptions) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.set_judgement_suppressed` | Independently suppress judgement settlement, visual feedback, and hit sounds in an offline session |
| `ark.game.get_clock_sample` | `() -> ArkClockSample?` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkTimingAPI.get_clock_sample` | Read the last cached audio clock observation without polling. Reports sequence, monotonic_ms, chart_ms, audio_ms, audio_origin_ms, drift_ms, correction_ms and rejected. Nil until sampled or after reset. |
| `ark.game.get_timing_policy` | `() -> ArkTimingPolicy` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkTimingAPI.get_timing_policy` | Query the active GameplayTimingService offset scaling and smooth audio sync policy |
| `ark.game.set_note_hide_after_ms` | `(cutoff_ms?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Signed 32-bit chart ms. Omit to clear the upper cutoff. |
| `ark.game.get_note_hide_after_ms` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | - | Return the active strict B upper-bound cutoff timestamp in milliseconds (INT32_MAX when disabled) |
| `ark.game.get_scene_generation` | `() -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `timeline_control` | `main_gl` | - | Return the monotonic GameScene generation counter incremented on each scene attach |
| `ark.game.get_eligibility` | `() -> ArkEligibility` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `timeline_control` | `main_gl` | `ArkGameplayAPI.get_eligibility` | Read session eligibility and capability_version. The preview, practice and no_fail records report supported, ready, permitted, eligible, busy, reason and retryable for this caller. Writes check again. |
| `ark.game.preview_seek` | `(req: ArkPreviewOptions\|integer, preview_id?: integer) -> ArkPreviewResult` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.execute_preview_transaction` | Execute a confirmable paused preview seek transaction with stale-ID rejection, atomic rollback, and irreversible NOT SAVED latch |
| `ark.game.cancel_preview` | `(restore_ms?: integer) -> ArkPreviewResult` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkGameplayAPI.cancel_preview` | Cancel an active preview session, restoring timeline to the original anchor while keeping BGM paused and NOT SAVED latched |
| `ark.game.apply_playback` | `(plan: ArkPlaybackPlanSpec) -> ArkPlaybackPlanReceipt` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkTimingAPI.apply_playback_plan` | Submit a unified single-commit recoverable playback plan with pre-write protection and reverse compensation on partial failure (experimental, ADR-003) |
| `ark.game.get_playback_status` | `(plan_id?: integer) -> ArkPlaybackPlanReceipt?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkTimingAPI.get_playback_plan_status` | Query the current or named playback plan receipt without mutating state (experimental, ADR-003) |
| `ark.game.cancel_playback` | `(plan_id?: integer) -> ArkPlaybackPlanReceipt` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkTimingAPI.cancel_playback_plan` | Cancel an in-flight asynchronous playback plan; returns existing terminal receipt if already settled (experimental, ADR-003) |
| `ark.game.recover_playback` | `(force_clear?: boolean) -> ArkPlaybackPlanReceipt` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkTimingAPI.recover_playback` | Explicitly recover from held_failure and optionally clear active timeline controls owned by this mod (experimental, ADR-003) |
| `ark.game.request_restart` | `(start_ms: integer, opts?: ArkRestartOptions) -> ArkPlaybackPlanReceipt` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `timeline_control` | `main_gl` | `ArkTimingAPI.request_restart` | Request an asynchronously confirmed GameScene restart awaiting next generation plus valid clock and audio evidence (experimental, ADR-003) |
| `ark.game.get_timeline_status` | `() -> ArkTimelineStatus` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkTimingAPI.get_timeline_status` | Read-only timeline status snapshot including A/B bounds, generations, write version, control lease, and held_failure state (experimental, ADR-003) |
| `ark.game.frame_geometry` | `() -> ArkFrameGeometrySnapshot` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkGeometryAPI.get_frame_geometry` | Read-only per-frame unified geometry snapshot shared by layout, hit-test, drag, overlay draw, gameplay, and WebView (experimental, ADR-003) |
| `ark.game.project_points` | `(points: ArkTrackVec3[], expected_scene_generation?: integer) -> ArkProjectedPoint[]?, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkGeometryAPI.project_batch` | Batch-project 3D world points to design-space screen coordinates using the current frame geometry snapshot (experimental, ADR-003) |
| `ark.game.unproject_points` | `(points: ArkPoint[], expected_scene_generation?: integer) -> ArkWorldRay[]?, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkGeometryAPI.unproject_batch` | Batch-unproject design-space screen points to 3D world rays using the cached inverse view-projection matrix (experimental, ADR-003) |
| `ark.game.on_viewport_changed` | `(cb: ArkViewportChangedCallback) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkGeometryAPI.subscribe_viewport_changed` | Subscribe to viewport, rotation, pixel-ratio, or safe-area changes; auto-released on mod unload (experimental, ADR-003) |
| `ark.game.off_viewport_changed` | `(token: integer) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | `ArkGeometryAPI.unsubscribe_viewport_changed` | Unsubscribe a viewport-changed listener by token (experimental, ADR-003) |

---

## `ark.play`

Programmatic play launch, intro cutscene hooks, and result listeners *（引入版本：`0.1`，所属契约域：`lua_services`，共 10 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.play.launch` | `(song_id: string, difficulty?: integer, options?: ArkLaunchOptions\|integer) -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | `ArkGameplayAPI.launch_song` | Acceptance returns true alone. Rejection returns false and an error. Default difficulty 2. Legacy integer mode accepted. Entry, cancellation and expiry are separate internal facts. |
| `ark.play.retry` | `() -> boolean, string?` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | One true on acceptance. False and an error on rejection. |
| `ark.play.on_before_launch` | `(callback: fun(request: ArkLaunchRequest): boolean?) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | Return false to veto. Token expires at owner teardown. |
| `ark.play.on_intro_cutscene` | `(callback: fun(intro: ArkIntro): boolean?) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.play.on_result` | `(callback: fun(result: ArkPlayResult)) -> integer` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | Observes the result once. Does not write or confirm persistence. |
| `ark.play.get_last_session` | `() -> ArkLastLaunch` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `song_select` | `main_gl` | - | - |
| `ark.play.request_launch` | `(song_id: string, difficulty?: integer, options?: ArkLaunchSpec) -> integer?, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.request_launch` | - |
| `ark.play.cancel_launch` | `(request_id: integer) -> boolean, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.cancel_launch` | - |
| `ark.play.get_launch_status` | `(request_id: integer) -> ArkLaunchReceipt?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | `song_select` | `main_gl` | `ArkSongSelectAPI.get_launch_status` | - |
| `ark.play.current_run` | `() -> ArkRunSnapshot?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |

---

## `ark.results`

Independent Results scene snapshot and return routing *（引入版本：`0.2`，所属契约域：`lua_services`，共 5 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.results.is_active` | `() -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.results.get_last_run` | `() -> ArkCompletedRun?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.results.retry` | `() -> boolean, string?` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.results.set_return_route` | `(route: string) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |
| `ark.results.get_return_route` | `() -> string` | <span class="ark-badge ark-badge-experimental">experimental</span> | `standard` | - | `main_gl` | - | - |

---

## `ark.input_pipeline`

Multi-touch gesture recognizers and dynamic hitboxes *（引入版本：`0.5`，所属契约域：`input_pipeline`，共 14 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.input_pipeline.is_ready` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkInputPipelineAPI.is_ready` | Return true when the advanced gameplay input pipeline hooks are installed. |
| `ark.input_pipeline.status` | `() -> ArkInputPipelineStatus` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | Query installed input hook flags, active modes, and registered callback counts. |
| `ark.input_pipeline.register_gesture_rule` | `(spec: ArkGestureRuleSpec, on_trigger?: ArkGestureTriggerCallback) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkInputPipelineAPI.register_gesture_rule` | Register a directional gesture recognizer rule; returns non-zero handle or 0 on failure. |
| `ark.input_pipeline.register_dynamic_area` | `(note_handle: integer, evaluator: ArkDynamicAreaEvaluator) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkInputPipelineAPI.register_dynamic_area` | Bind a dynamic hitbox evaluator to a live note handle; returns non-zero handle or 0. |
| `ark.input_pipeline.set_arctap_horizontal_span` | `(note_handle: integer, center_x: number, half_width_px: number) -> boolean` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkInputPipelineAPI.set_arctap_horizontal_span` | Override the horizontal hit span of a live ArcTap note in offline sandbox mode. |
| `ark.input_pipeline.on_touch_move` | `(callback: ArkTouchMoveCallback) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | Subscribe to active finger samples on touch move updates; returns non-zero token. |
| `ark.input_pipeline.get_active_fingers` | `() -> ArkActiveFinger[]` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | Return a snapshot of currently tracked active fingers in screen, sky, and ground coordinates. |
| `ark.input_pipeline.on_continuous_tick` | `(callback: ArkContinuousTickCallback) -> integer` | <span class="ark-badge ark-badge-experimental">experimental</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | Subscribe to continuous per-tick gameplay input updates; returns non-zero token. |
| `ark.input_pipeline.set_autoplay` | `(enabled: boolean, target_delta_ms?: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | `ArkInputPipelineAPI.set_autoplay` | Enable or disable offline sandbox autoplay with optional timing offset in milliseconds. |
| `ark.input_pipeline.set_timing_windows` | `(windows: ArkTimingWindowOverride) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | Override judgement timing windows (max_pure_ms, pure_ms, far_ms, lost_ms) in offline mode. |
| `ark.input_pipeline.clear_timing_windows` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | Clear this mod's judgement timing window override. |
| `ark.input_pipeline.unregister` | `(handle: integer) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `custom_chart` | `main_gl` | - | Unregister a gesture rule, dynamic area, touch-move, or continuous-tick handle owned by this mod. |
| `ark.input_pipeline.set_game_input_blocked` | `(blocked: boolean, opts?: ArkGameInputBlockOptions) -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | `ArkInputPipelineAPI.set_game_input_blocked` | Block or unblock underlying game touch, back key, and keyboard input (scoped per mod_id) |
| `ark.input_pipeline.is_game_input_blocked` | `() -> boolean` | <span class="ark-badge ark-badge-stable">stable</span> | `standard` | `hud_overlay` | `main_gl` | - | Return whether any mod is currently blocking underlying game input |

---

## `ark.anomaly`

SpecialSceneModifier policies and timeline events *（引入版本：`0.1`，所属契约域：`gameplay`，共 5 个函数）*

| 函数名 | 签名 | 稳定性 | 沙箱层级 | 所需权限 | 线程 | 对应 C-ABI | 说明 |
| :--- | :--- | :---: | :---: | :---: | :---: | :--- | :--- |
| `ark.anomaly.set_policy` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `anomaly_visual` | `main_gl` | - | - |
| `ark.anomaly.on_event` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `anomaly_visual` | `main_gl` | - | - |
| `ark.anomaly.load_specialscene_json` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `anomaly_visual` | `main_gl` | - | - |
| `ark.anomaly.unregister_specialscene` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `anomaly_visual` | `main_gl` | - | - |
| `ark.anomaly.on_specialscene_action` | `(...)` | <span class="ark-badge ark-badge-stable">stable</span> | <span class="ark-badge ark-badge-offline">offline</span> | `anomaly_visual` | `main_gl` | - | - |

