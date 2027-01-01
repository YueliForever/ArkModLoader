#ifndef ARK_ABI_ASSERTIONS_H
#define ARK_ABI_ASSERTIONS_H

/**
 * ArkModLoader C-ABI Compile-Time Layout Locks (Frozen v2.0, ADR-005).
 *
 * Included in both C11 and C++20 translation units across every target architecture
 * (Windows x64 MSVC, Linux x64 Clang, Android arm64-v8a Clang, iOS arm64 Clang).
 * Ensures C11/C++20 layout consistency and catches unintentional padding/alignment drift.
 * All future 2.x additions are strictly append-only on layered/domain versioned API tables.
 */

#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"
#include "ark_audio_api.h"
#include "ark_capabilities_api.h"
#include "ark_chart_pipeline_api.h"
#include "ark_diagnostics_api.h"
#include "ark_gameplay_api.h"
#include "ark_gameplay_visuals_api.h"
#include "ark_geometry_api.h"
#include "ark_graphics_media_api.h"
#include "ark_graphics_post_api.h"
#include "ark_host_binding_api.h"
#include "ark_host_binding_meta_api.h"
#include "ark_host_hook_api.h"
#include "ark_host_json_api.h"
#include "ark_host_lifecycle_api.h"
#include "ark_host_lua_bridge_api.h"
#include "ark_host_vfs_api.h"
#include "ark_i18n_theme_api.h"
#include "ark_input_judge_ext_api.h"
#include "ark_input_pipeline_api.h"
#include "ark_live_art_api.h"
#include "ark_live_catalog_api.h"
#include "ark_modes_api.h"
#include "ark_net_api.h"
#include "ark_note_group_render_api.h"
#include "ark_partner_api.h"
#include "ark_platform_bridge_api.h"
#include "ark_replay_api.h"
#include "ark_runtime_services_api.h"
#include "ark_scene_api.h"
#include "ark_scenecontrol_api.h"
#include "ark_song_select_api.h"
#include "ark_story_vn_api.h"
#include "ark_timing_api.h"
#include "ark_ui_tree_api.h"
#include "ark_updater_api.h"
#include "ark_webview_api.h"

#ifdef __cplusplus
#define ARK_STATIC_ASSERT(cond, msg) static_assert((cond), msg)
#else
#define ARK_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)
#endif

/* --- 1. Core frozen v2.x version packing & capability bit locks --- */
ARK_STATIC_ASSERT(ARK_API_VERSION_MAJOR == 2u, "Frozen C-ABI major version must be 2");
ARK_STATIC_ASSERT(ARK_API_VERSION_MINOR == 2u, "C-ABI v2.2 minor version check");
ARK_STATIC_ASSERT(ARK_API_VERSION_PACKED == 0x00020002u, "Packed C-ABI v2.2 version lock");
ARK_STATIC_ASSERT(ARK_API_VERSION_MAJOR_OF(ARK_API_VERSION_PACKED) == ARK_API_VERSION_MAJOR, "Version major unpack mismatch");
ARK_STATIC_ASSERT(ARK_API_VERSION_MINOR_OF(ARK_API_VERSION_PACKED) == ARK_API_VERSION_MINOR, "Version minor unpack mismatch");
ARK_STATIC_ASSERT(sizeof(ArkSceneHandle) == 8, "ArkSceneHandle must be 64-bit generation handle");
ARK_STATIC_ASSERT(sizeof(ArkLuaTableHandle) == 8, "ArkLuaTableHandle must be 64-bit handle");
ARK_STATIC_ASSERT(sizeof(ArkLuaCallbackRef) == 8, "ArkLuaCallbackRef must be 64-bit handle");
ARK_STATIC_ASSERT(sizeof(ArkJsonNodeId) == 4, "ArkJsonNodeId must be 32-bit node handle");

ARK_STATIC_ASSERT(ARK_CAP_NONE == 0u, "ARK_CAP_NONE bit lock");
ARK_STATIC_ASSERT(ARK_CAP_VFS_OVERLAY == (1u << 0), "ARK_CAP_VFS_OVERLAY bit lock");
ARK_STATIC_ASSERT(ARK_CAP_HUD_OVERLAY == (1u << 1), "ARK_CAP_HUD_OVERLAY bit lock");
ARK_STATIC_ASSERT(ARK_CAP_CUSTOM_CHART == (1u << 2), "ARK_CAP_CUSTOM_CHART bit lock");
ARK_STATIC_ASSERT(ARK_CAP_TIMELINE_CONTROL == (1u << 3), "ARK_CAP_TIMELINE_CONTROL bit lock");
ARK_STATIC_ASSERT(ARK_CAP_ANOMALY_VISUAL == (1u << 4), "ARK_CAP_ANOMALY_VISUAL bit lock");
ARK_STATIC_ASSERT(ARK_CAP_STORY_SCRIPT == (1u << 5), "ARK_CAP_STORY_SCRIPT bit lock");
ARK_STATIC_ASSERT(ARK_CAP_LOCAL_IPC == (1u << 6), "ARK_CAP_LOCAL_IPC bit lock");
ARK_STATIC_ASSERT(ARK_CAP_AUDIO_CONTROL == (1u << 7), "ARK_CAP_AUDIO_CONTROL bit lock");
ARK_STATIC_ASSERT(ARK_CAP_SONG_SELECT == (1u << 8), "ARK_CAP_SONG_SELECT bit lock");
ARK_STATIC_ASSERT(ARK_CAP_NET_OBSERVE == (1u << 9), "ARK_CAP_NET_OBSERVE bit lock");
ARK_STATIC_ASSERT(ARK_CAP_NET_ROUTE == (1u << 10), "ARK_CAP_NET_ROUTE bit lock");
ARK_STATIC_ASSERT(ARK_CAP_NATIVE_HOOK == (1u << 11), "ARK_CAP_NATIVE_HOOK bit lock");
ARK_STATIC_ASSERT(ARK_CAP_PLATFORM_UI == (1u << 12), "ARK_CAP_PLATFORM_UI bit lock");
ARK_STATIC_ASSERT(ARK_CAP_FILE_IMPORT == (1u << 13), "ARK_CAP_FILE_IMPORT bit lock");
ARK_STATIC_ASSERT(ARK_CAP_COMMUNITY_SERVER == (1u << 14), "ARK_CAP_COMMUNITY_SERVER bit lock");
ARK_STATIC_ASSERT(ARK_CAP_ENGINE_REFLECT == (1u << 15), "ARK_CAP_ENGINE_REFLECT bit lock");

/* --- 2. Enum ABI width locks (all public C-ABI enums must be 4 bytes) --- */
ARK_STATIC_ASSERT(sizeof(ArkLogLevel) == 4, "ArkLogLevel size lock");
ARK_STATIC_ASSERT(sizeof(ArkCapabilityFlags) == 4, "ArkCapabilityFlags size lock");
ARK_STATIC_ASSERT(sizeof(ArkSandboxMode) == 4, "ArkSandboxMode size lock");
ARK_STATIC_ASSERT(sizeof(ArkNetworkMode) == 4, "ArkNetworkMode size lock");
ARK_STATIC_ASSERT(sizeof(ArkHookKind) == 4, "ArkHookKind size lock");
ARK_STATIC_ASSERT(sizeof(ArkValueType) == 4, "ArkValueType size lock");
ARK_STATIC_ASSERT(sizeof(ArkLuaAccessTier) == 4, "ArkLuaAccessTier size lock");
ARK_STATIC_ASSERT(sizeof(ArkLuaThreadAffinity) == 4, "ArkLuaThreadAffinity size lock");
ARK_STATIC_ASSERT(sizeof(ArkLuaStability) == 4, "ArkLuaStability size lock");
ARK_STATIC_ASSERT(sizeof(ArkNodeTransform3D) == 4, "ArkNodeTransform3D size lock");
ARK_STATIC_ASSERT(sizeof(ArkTrackTouchPhase) == 4, "ArkTrackTouchPhase size lock");
ARK_STATIC_ASSERT(sizeof(ArkCustomNoteCarrier) == 4, "ArkCustomNoteCarrier size lock");
ARK_STATIC_ASSERT(sizeof(ArkRenderPassStage) == 4, "ArkRenderPassStage size lock");
ARK_STATIC_ASSERT(sizeof(ArkPartnerGaugeKind) == 4, "ArkPartnerGaugeKind size lock");
ARK_STATIC_ASSERT(sizeof(ArkModifierCategory) == 4, "ArkModifierCategory size lock");
ARK_STATIC_ASSERT(sizeof(ArkCourseGaugeMode) == 4, "ArkCourseGaugeMode size lock");
ARK_STATIC_ASSERT(sizeof(ArkJsonKind) == 4, "ArkJsonKind size lock");
ARK_STATIC_ASSERT(sizeof(ArkWebViewMode) == 4, "ArkWebViewMode size lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioStatusCode) == 4, "ArkAudioStatusCode size lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioScope) == 4, "ArkAudioScope size lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioStateEventKind) == 4, "ArkAudioStateEventKind size lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioBgmOp) == 4, "ArkAudioBgmOp size lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioSfxOp) == 4, "ArkAudioSfxOp size lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioWaveformState) == 4, "ArkAudioWaveformState size lock");
ARK_STATIC_ASSERT(sizeof(ArkTimingStatusCode) == 4, "ArkTimingStatusCode size lock");
ARK_STATIC_ASSERT(sizeof(ArkTimingClockStatus) == 4, "ArkTimingClockStatus size lock");
ARK_STATIC_ASSERT(sizeof(ArkTimingFieldOp) == 4, "ArkTimingFieldOp size lock");
ARK_STATIC_ASSERT(sizeof(ArkPlaybackAction) == 4, "ArkPlaybackAction size lock");
ARK_STATIC_ASSERT(sizeof(ArkPlaybackPlanState) == 4, "ArkPlaybackPlanState size lock");
ARK_STATIC_ASSERT(sizeof(ArkEventResult) == 4, "ArkEventResult size lock");
ARK_STATIC_ASSERT(sizeof(ArkDispatchStatus) == 4, "ArkDispatchStatus size lock");
ARK_STATIC_ASSERT(sizeof(ArkSceneStatusCode) == 4, "ArkSceneStatusCode size lock");
ARK_STATIC_ASSERT(sizeof(ArkScenePhase) == 4, "ArkScenePhase size lock");
ARK_STATIC_ASSERT(sizeof(ArkSceneTransitionState) == 4, "ArkSceneTransitionState size lock");
ARK_STATIC_ASSERT(sizeof(ArkSceneFocusBlock) == 4, "ArkSceneFocusBlock size lock");
ARK_STATIC_ASSERT(sizeof(ArkSongSelectStatusCode) == 4, "ArkSongSelectStatusCode size lock");
ARK_STATIC_ASSERT(sizeof(ArkSongSelectSortKey) == 4, "ArkSongSelectSortKey size lock");
ARK_STATIC_ASSERT(sizeof(ArkSongLaunchPhase) == 4, "ArkSongLaunchPhase size lock");
ARK_STATIC_ASSERT(sizeof(ArkGameplayVisualsStatus) == 4, "ArkGameplayVisualsStatus size lock");
ARK_STATIC_ASSERT(sizeof(ArkNativeVisualTargetId) == 4, "ArkNativeVisualTargetId size lock");
ARK_STATIC_ASSERT(sizeof(ArkNoteGroupRenderStatus) == 4, "ArkNoteGroupRenderStatus size lock");
ARK_STATIC_ASSERT(sizeof(ArkGraphicsPostStatus) == 4, "ArkGraphicsPostStatus size lock");
ARK_STATIC_ASSERT(sizeof(ArkPostEffectMask) == 4, "ArkPostEffectMask size lock");
ARK_STATIC_ASSERT(sizeof(ArkInputJudgeExtStatus) == 4, "ArkInputJudgeExtStatus size lock");
ARK_STATIC_ASSERT(sizeof(ArkJudgementKind) == 4, "ArkJudgementKind size lock");

/* --- 3. Fixed-width architecture-independent POD struct locks --- */
ARK_STATIC_ASSERT(sizeof(ArkGameplaySnapshot) == 36, "ArkGameplaySnapshot size lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplaySnapshot, time_ms) == 4, "ArkGameplaySnapshot::time_ms offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplaySnapshot, lost) == 32, "ArkGameplaySnapshot::lost offset lock");

ARK_STATIC_ASSERT(sizeof(ArkNoteJudgedInfo) == 64, "ArkNoteJudgedInfo size lock");
ARK_STATIC_ASSERT(offsetof(ArkNoteJudgedInfo, note_id) == 12, "ArkNoteJudgedInfo::note_id offset lock");
ARK_STATIC_ASSERT(offsetof(ArkNoteJudgedInfo, mean_delta_ms) == 48, "ArkNoteJudgedInfo::mean_delta_ms offset lock");
ARK_STATIC_ASSERT(offsetof(ArkNoteJudgedInfo, unstable_rate) == 56, "ArkNoteJudgedInfo::unstable_rate offset lock");

ARK_STATIC_ASSERT(sizeof(ArkSandboxChangedEvent) == 4, "ArkSandboxChangedEvent size lock");
ARK_STATIC_ASSERT(sizeof(ArkModUnloadedEvent) == 128, "ArkModUnloadedEvent size lock");
ARK_STATIC_ASSERT(sizeof(ArkGameplayChartReadyEvent) == 152, "ArkGameplayChartReadyEvent size lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayChartReadyEvent, song_id) == 24, "ArkGameplayChartReadyEvent::song_id offset lock");
ARK_STATIC_ASSERT(sizeof(ArkGameplayFrameEvent) == 36, "ArkGameplayFrameEvent size lock");
ARK_STATIC_ASSERT(sizeof(ArkGameplayNoteJudgedEvent) == 104, "ArkGameplayNoteJudgedEvent size lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayNoteJudgedEvent, snapshot) == 64, "ArkGameplayNoteJudgedEvent::snapshot offset lock");
ARK_STATIC_ASSERT(sizeof(ArkGameplayTouchSampleEvent) == 24, "ArkGameplayTouchSampleEvent size lock");
ARK_STATIC_ASSERT(sizeof(ArkGameplayExitEvent) == 64, "ArkGameplayExitEvent size lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayExitEvent, mean_delta_ms) == 48, "ArkGameplayExitEvent::mean_delta_ms offset lock");
ARK_STATIC_ASSERT(sizeof(ArkGameplaySettleEvent) == 304, "ArkGameplaySettleEvent size lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplaySettleEvent, chart_song_id) == 48, "ArkGameplaySettleEvent::chart_song_id offset lock");
ARK_STATIC_ASSERT(sizeof(ArkGameplayActiveSceneEvent) == 16, "ArkGameplayActiveSceneEvent size lock");
ARK_STATIC_ASSERT(sizeof(ArkNoteRenderTransformCtx) == 64, "ArkNoteRenderTransformCtx size lock");
ARK_STATIC_ASSERT(sizeof(ArkLocalCustomSongInfo) == 136, "ArkLocalCustomSongInfo size lock");
ARK_STATIC_ASSERT(sizeof(ArkUiVisibleRect) == 16, "ArkUiVisibleRect size lock");

ARK_STATIC_ASSERT(sizeof(ArkVec3) == 12, "ArkVec3 size lock");
ARK_STATIC_ASSERT(sizeof(ArkProjectedPoint) == 20, "ArkProjectedPoint size lock");
ARK_STATIC_ASSERT(sizeof(ArkWorldRay) == 24, "ArkWorldRay size lock");
ARK_STATIC_ASSERT(sizeof(ArkTrackLaneSpec) == 28, "ArkTrackLaneSpec size lock");
ARK_STATIC_ASSERT(sizeof(ArkTrackMeshVertex) == 12, "ArkTrackMeshVertex size lock");
ARK_STATIC_ASSERT(sizeof(ArkTrackMesh3DVertex) == 16, "ArkTrackMesh3DVertex size lock");
ARK_STATIC_ASSERT(sizeof(ArkTrackLaneHit) == 32, "ArkTrackLaneHit size lock");
ARK_STATIC_ASSERT(sizeof(ArkTrackTouch) == 64, "ArkTrackTouch size lock");
ARK_STATIC_ASSERT(offsetof(ArkTrackTouch, hit) == 32, "ArkTrackTouch::hit offset lock");
ARK_STATIC_ASSERT(sizeof(ArkNoteHitboxSpec) == 24, "ArkNoteHitboxSpec size lock");
ARK_STATIC_ASSERT(sizeof(ArkCustomAffParseOutput) == 184, "ArkCustomAffParseOutput size lock");
ARK_STATIC_ASSERT(offsetof(ArkCustomAffParseOutput, hitbox) == 32, "ArkCustomAffParseOutput::hitbox offset lock");
ARK_STATIC_ASSERT(offsetof(ArkCustomAffParseOutput, track_lane_id) == 56, "ArkCustomAffParseOutput::track_lane_id offset lock");
ARK_STATIC_ASSERT(sizeof(ArkNoteJudgeDecision) == 12, "ArkNoteJudgeDecision size lock");

ARK_STATIC_ASSERT(sizeof(ArkTimingGroupProps) == 16, "ArkTimingGroupProps size lock");
ARK_STATIC_ASSERT(sizeof(ArkTimingInjectionEvent) == 20, "ArkTimingInjectionEvent size lock");
ARK_STATIC_ASSERT(sizeof(ArkDynamicAreaBounds) == 20, "ArkDynamicAreaBounds size lock");
ARK_STATIC_ASSERT(sizeof(ArkTimingWindowOverride) == 16, "ArkTimingWindowOverride size lock");
ARK_STATIC_ASSERT(sizeof(ArkQuadVertex3D) == 24, "ArkQuadVertex3D must match Cocos2d-x V3F_C4B_T2F (24B)");
ARK_STATIC_ASSERT(sizeof(ArkLiveArtTilt) == 12, "ArkLiveArtTilt size lock");
ARK_STATIC_ASSERT(sizeof(ArkLiveCatalogStatus) == 48, "ArkLiveCatalogStatus size lock");
ARK_STATIC_ASSERT(offsetof(ArkLiveCatalogStatus, retired_index_bytes) == 32, "ArkLiveCatalogStatus::retired_index_bytes offset lock");
ARK_STATIC_ASSERT(sizeof(ArkPlatformBridgeStatus) == 524, "ArkPlatformBridgeStatus size lock");
ARK_STATIC_ASSERT(sizeof(ArkAssetStoreRecord) == 848, "ArkAssetStoreRecord size lock");
ARK_STATIC_ASSERT(offsetof(ArkAssetStoreRecord, total_bytes) == 840, "ArkAssetStoreRecord::total_bytes offset lock");
ARK_STATIC_ASSERT(sizeof(ArkSkillTickState) == 48, "ArkSkillTickState size lock");
ARK_STATIC_ASSERT(sizeof(ArkPartnerServiceStatus) == 280, "ArkPartnerServiceStatus size lock");
ARK_STATIC_ASSERT(sizeof(ArkCourseRunSnapshot) == 312, "ArkCourseRunSnapshot size lock");
ARK_STATIC_ASSERT(offsetof(ArkCourseRunSnapshot, run_id) == 8, "ArkCourseRunSnapshot::run_id offset lock");
ARK_STATIC_ASSERT(sizeof(ArkGhostPaceSnapshot) == 328, "ArkGhostPaceSnapshot size lock");
ARK_STATIC_ASSERT(sizeof(ArkStoryVnStatus) == 36, "ArkStoryVnStatus size lock");
ARK_STATIC_ASSERT(sizeof(ArkScenecontrolStatus) == 160, "ArkScenecontrolStatus size lock");
ARK_STATIC_ASSERT(offsetof(ArkScenecontrolStatus, active_source_id) == 32, "ArkScenecontrolStatus::active_source_id offset lock");
ARK_STATIC_ASSERT(sizeof(ArkArcpkgImportSummary) == 660, "ArkArcpkgImportSummary size lock");
ARK_STATIC_ASSERT(offsetof(ArkArcpkgImportSummary, first_output_dir) == 148, "ArkArcpkgImportSummary::first_output_dir offset lock");
ARK_STATIC_ASSERT(sizeof(ArkNetCommunityProfile) == 1224, "ArkNetCommunityProfile size lock");
ARK_STATIC_ASSERT(sizeof(ArkNetServerInfo) == 520, "ArkNetServerInfo size lock");
ARK_STATIC_ASSERT(sizeof(ArkHostAppInfo) == 1576, "ArkHostAppInfo size lock");
ARK_STATIC_ASSERT(sizeof(ArkCrashStatusSnapshot) == 472, "ArkCrashStatusSnapshot size lock");
ARK_STATIC_ASSERT(sizeof(ArkDiagnosticsStatus) == 1116, "ArkDiagnosticsStatus size lock");
ARK_STATIC_ASSERT(sizeof(ArkUpdaterStatus) == 1812, "ArkUpdaterStatus size lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioStatus) == 56, "ArkAudioStatus size lock");
ARK_STATIC_ASSERT(offsetof(ArkAudioStatus, source_generation) == 8, "ArkAudioStatus::source_generation offset lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioRateStatus) == 112, "ArkAudioRateStatus size lock");
ARK_STATIC_ASSERT(offsetof(ArkAudioRateStatus, diagnostic_code) == 48, "ArkAudioRateStatus::diagnostic_code offset lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioBgmReceipt) == 32, "ArkAudioBgmReceipt size lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioRateRequest) == 24, "ArkAudioRateRequest size lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioWaveformStatus) == 160, "ArkAudioWaveformStatus size lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioStateEvent) == 120, "ArkAudioStateEvent size lock");
ARK_STATIC_ASSERT(offsetof(ArkAudioStateEvent, diagnostic_code) == 56, "ArkAudioStateEvent::diagnostic_code offset lock");
ARK_STATIC_ASSERT(sizeof(ArkTimingClockSample) == 72, "ArkTimingClockSample size lock");
ARK_STATIC_ASSERT(offsetof(ArkTimingClockSample, chart_ms) == 48, "ArkTimingClockSample::chart_ms offset lock");
ARK_STATIC_ASSERT(sizeof(ArkTimelineStatus) == 160, "ArkTimelineStatus size lock");
ARK_STATIC_ASSERT(offsetof(ArkTimelineStatus, held_failure_reason) == 96, "ArkTimelineStatus::held_failure_reason offset lock");
ARK_STATIC_ASSERT(sizeof(ArkTimingPolicy) == 32, "ArkTimingPolicy size lock");
ARK_STATIC_ASSERT(sizeof(ArkTimingPolicyPatch) == 32, "ArkTimingPolicyPatch size lock");
ARK_STATIC_ASSERT(sizeof(ArkTimingControlReceipt) == 40, "ArkTimingControlReceipt size lock");
ARK_STATIC_ASSERT(sizeof(ArkPlaybackPlanSpec) == 80, "ArkPlaybackPlanSpec size lock");
ARK_STATIC_ASSERT(offsetof(ArkPlaybackPlanSpec, rate_value) == 56, "ArkPlaybackPlanSpec::rate_value offset lock");
ARK_STATIC_ASSERT(sizeof(ArkPlaybackPlanReceipt) == 224, "ArkPlaybackPlanReceipt size lock");
ARK_STATIC_ASSERT(offsetof(ArkPlaybackPlanReceipt, error_code) == 96, "ArkPlaybackPlanReceipt::error_code offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPlaybackPlanReceipt, diagnostic_code) == 160, "ArkPlaybackPlanReceipt::diagnostic_code offset lock");
ARK_STATIC_ASSERT(sizeof(ArkTimingSeekRequest) == 32, "ArkTimingSeekRequest size lock");
ARK_STATIC_ASSERT(sizeof(ArkTimingSeekReceipt) == 104, "ArkTimingSeekReceipt size lock");

ARK_STATIC_ASSERT(sizeof(ArkSourceTimeSnapshot) == 96, "ArkSourceTimeSnapshot size lock");
ARK_STATIC_ASSERT(offsetof(ArkSourceTimeSnapshot, source_ms) == 16, "ArkSourceTimeSnapshot::source_ms offset lock");
ARK_STATIC_ASSERT(offsetof(ArkSourceTimeSnapshot, held_arc_x) == 80, "ArkSourceTimeSnapshot::held_arc_x offset lock");
ARK_STATIC_ASSERT(sizeof(ArkTimingQueryResult) == 24, "ArkTimingQueryResult size lock");
ARK_STATIC_ASSERT(offsetof(ArkTimingQueryResult, floor_position) == 8, "ArkTimingQueryResult::floor_position offset lock");
ARK_STATIC_ASSERT(sizeof(ArkCameraPose) == 48, "ArkCameraPose size lock");
ARK_STATIC_ASSERT(offsetof(ArkCameraPose, quat_x) == 20, "ArkCameraPose::quat_x offset lock");
ARK_STATIC_ASSERT(sizeof(ArkCameraPlane) == 88, "ArkCameraPlane size lock");
ARK_STATIC_ASSERT(offsetof(ArkCameraPlane, units_per_point) == 72, "ArkCameraPlane::units_per_point offset lock");
ARK_STATIC_ASSERT(sizeof(ArkNativeVisualTargetHandle) == 32, "ArkNativeVisualTargetHandle size lock");
ARK_STATIC_ASSERT(offsetof(ArkNativeVisualTargetHandle, node_handle) == 8, "ArkNativeVisualTargetHandle::node_handle offset lock");
ARK_STATIC_ASSERT(sizeof(ArkScreenRect2D) == 16, "ArkScreenRect2D size lock");
ARK_STATIC_ASSERT(sizeof(ArkNoteGroupRenderState) == 176, "ArkNoteGroupRenderState size lock");
ARK_STATIC_ASSERT(offsetof(ArkNoteGroupRenderState, individual) == 72, "ArkNoteGroupRenderState::individual offset lock");
ARK_STATIC_ASSERT(offsetof(ArkNoteGroupRenderState, color) == 136, "ArkNoteGroupRenderState::color offset lock");
ARK_STATIC_ASSERT(offsetof(ArkNoteGroupRenderState, visible) == 172, "ArkNoteGroupRenderState::visible offset lock");
ARK_STATIC_ASSERT(sizeof(ArkArcColorEntry) == 16, "ArkArcColorEntry size lock");
ARK_STATIC_ASSERT(sizeof(ArkSpriteCreateDesc) == 64, "ArkSpriteCreateDesc size lock");
ARK_STATIC_ASSERT(offsetof(ArkSpriteCreateDesc, blend_src) == 32, "ArkSpriteCreateDesc::blend_src offset lock");
ARK_STATIC_ASSERT(sizeof(ArkPostProcessState) == 368, "ArkPostProcessState size lock");
ARK_STATIC_ASSERT(offsetof(ArkPostProcessState, bloom_color) == 128, "ArkPostProcessState::bloom_color offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPostProcessState, grade) == 176, "ArkPostProcessState::grade offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPostProcessState, exposure) == 320, "ArkPostProcessState::exposure offset lock");
ARK_STATIC_ASSERT(sizeof(ArkGroupJudgeTransform) == 36, "ArkGroupJudgeTransform size lock");
ARK_STATIC_ASSERT(offsetof(ArkGroupJudgeTransform, offset) == 8, "ArkGroupJudgeTransform::offset offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGroupJudgeTransform, size) == 20, "ArkGroupJudgeTransform::size offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGroupJudgeTransform, result_map) == 28, "ArkGroupJudgeTransform::result_map offset lock");
ARK_STATIC_ASSERT(sizeof(ArkJudgementStreamEvent) == 32, "ArkJudgementStreamEvent size lock");
ARK_STATIC_ASSERT(offsetof(ArkJudgementStreamEvent, judgement_kind) == 8, "ArkJudgementStreamEvent::judgement_kind offset lock");
ARK_STATIC_ASSERT(offsetof(ArkJudgementStreamEvent, post_score) == 16, "ArkJudgementStreamEvent::post_score offset lock");
ARK_STATIC_ASSERT(offsetof(ArkJudgementStreamEvent, flags) == 28, "ArkJudgementStreamEvent::flags offset lock");

/* --- 4. Uniform API table header contract (api_version @ 0, struct_size @ 4) --- */
#define ARK_ASSERT_API_TABLE_HEADER(TableType)                                         \
    ARK_STATIC_ASSERT(offsetof(TableType, api_version) == 0, #TableType " api_version @ 0"); \
    ARK_STATIC_ASSERT(offsetof(TableType, struct_size) == 4, #TableType " struct_size @ 4")

ARK_ASSERT_API_TABLE_HEADER(ArkHostAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkHostVfsAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkHostLifecycleAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkHostHookAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkHostBindingAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkHostBindingMetaAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkHostLuaBridgeAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkHostJsonAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkCapabilitiesAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkShadowVTableAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkGameplayAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkGameplayVisualsAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkNoteGroupRenderAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkGeometryAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkChartPipelineAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkInputPipelineAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkInputJudgeExtAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkGraphicsMediaAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkGraphicsPostAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkUiTreeAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkLiveArtAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkLiveCatalogAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkPlatformBridgeAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkI18nThemeAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkPartnerSkillAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkModesAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkNetAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkReplayAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkRuntimeServicesAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkStoryVnAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkScenecontrolAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkDiagnosticsAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkUpdaterAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkAudioAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkTimingAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkSceneAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkSongSelectAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkWebViewAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkDispatchAPI);
ARK_ASSERT_API_TABLE_HEADER(ArkEventV2API);

/* --- 5. 64-bit ABI layout locks (Android arm64-v8a, iOS arm64, Win64, Linux x86_64) --- */
#if UINTPTR_MAX == UINT64_MAX
ARK_STATIC_ASSERT(sizeof(void*) == 8, "64-bit pointer size check");
ARK_STATIC_ASSERT(sizeof(size_t) == 8, "64-bit size_t size check");

/* Core structs */
ARK_STATIC_ASSERT(sizeof(ArkStringView) == 16, "ArkStringView 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkModMetadata) == 32, "ArkModMetadata 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkModMetadata, capabilities) == 24, "ArkModMetadata::capabilities offset lock");
ARK_STATIC_ASSERT(sizeof(ArkSceneEventInfo) == 24, "ArkSceneEventInfo 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkSceneEventInfo, scene_name) == 16, "ArkSceneEventInfo::scene_name offset lock");
ARK_STATIC_ASSERT(sizeof(ArkRttiClassInfo) == 24, "ArkRttiClassInfo 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkHookResult) == 24, "ArkHookResult 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkModApiExport) == 32, "ArkModApiExport 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkModApiExport, api_table) == 24, "ArkModApiExport::api_table offset lock");
ARK_STATIC_ASSERT(sizeof(ArkModBinaryEvent) == 32, "ArkModBinaryEvent 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkModBinaryEvent, payload_data) == 24, "ArkModBinaryEvent::payload_data offset lock");
ARK_STATIC_ASSERT(sizeof(ArkValue) == 56, "ArkValue 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkValue, int_val) == 8, "ArkValue::int_val offset lock");
ARK_STATIC_ASSERT(offsetof(ArkValue, str_val) == 24, "ArkValue::str_val offset lock");
ARK_STATIC_ASSERT(offsetof(ArkValue, callback_ref) == 48, "ArkValue::callback_ref offset lock");
ARK_STATIC_ASSERT(sizeof(ArkNativeLuaFunctionSpec) == 72, "ArkNativeLuaFunctionSpec 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkNativeLuaFunctionSpec, required_capability) == 24, "ArkNativeLuaFunctionSpec::required_capability offset lock");
ARK_STATIC_ASSERT(offsetof(ArkNativeLuaFunctionSpec, auto_gate_capability) == 64, "ArkNativeLuaFunctionSpec::auto_gate_capability offset lock");
ARK_STATIC_ASSERT(sizeof(ArkNativeLuaNamespaceSpec) == 48, "ArkNativeLuaNamespaceSpec 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkNativeLuaNamespaceSpec, default_stability) == 40, "ArkNativeLuaNamespaceSpec::default_stability offset lock");
ARK_STATIC_ASSERT(sizeof(ArkVerifiedSymbolInfo) == 40, "ArkVerifiedSymbolInfo 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkNativeLuaSceneRoleSpec) == 48, "ArkNativeLuaSceneRoleSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkNativeLuaHookPayloadSpec) == 40, "ArkNativeLuaHookPayloadSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkPlayLaunchOptions) == 32, "ArkPlayLaunchOptions 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkTweenHandleSpec) == 64, "ArkTweenHandleSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkLiveArtSimplePart) == 24, "ArkLiveArtSimplePart 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkLiveArtSimpleExpr) == 24, "ArkLiveArtSimpleExpr 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkLiveArtSimpleSpawnSpec) == 56, "ArkLiveArtSimpleSpawnSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkRegistryAttrPair) == 16, "ArkRegistryAttrPair 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkRegistryDescriptorSpec) == 48, "ArkRegistryDescriptorSpec 64-bit size lock");

/* Pointer-bearing domain POD structs */
ARK_STATIC_ASSERT(sizeof(ArkCustomAffParseInput) == 32, "ArkCustomAffParseInput 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkNoteRenderContext) == 88, "ArkNoteRenderContext 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkNoteRenderContext, custom_type) == 8, "ArkNoteRenderContext::custom_type offset lock");
ARK_STATIC_ASSERT(sizeof(ArkNoteJudgeContext) == 64, "ArkNoteJudgeContext 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkNoteJudgeContext, track_lane_handle) == 24, "ArkNoteJudgeContext::track_lane_handle offset lock");
ARK_STATIC_ASSERT(sizeof(ArkCustomNoteTypeDesc) == 64, "ArkCustomNoteTypeDesc 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkCustomNoteTypeDesc, parse) == 32, "ArkCustomNoteTypeDesc::parse offset lock");
ARK_STATIC_ASSERT(sizeof(ArkTokenStreamOps) == 64, "ArkTokenStreamOps 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkActiveFingerSample) == 48, "ArkActiveFingerSample 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkGestureRuleSpec) == 56, "ArkGestureRuleSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkUiNodeInfo) == 344, "ArkUiNodeInfo 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkLiveArtBackendDriver) == 56, "ArkLiveArtBackendDriver 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkLivePackSpec) == 32, "ArkLivePackSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkLiveSongSpec) == 88, "ArkLiveSongSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkPartnerVisualOverride) == 64, "ArkPartnerVisualOverride 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkCustomPartnerSpec) == 96, "ArkCustomPartnerSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkCustomSkillSpec) == 72, "ArkCustomSkillSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkSkillDecision) == 24, "ArkSkillDecision 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkReplayPlaybackSnapshot) == 304, "ArkReplayPlaybackSnapshot 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkReplayPlaybackSnapshot, touch_cursor) == 32, "ArkReplayPlaybackSnapshot::touch_cursor offset lock");
ARK_STATIC_ASSERT(sizeof(ArkNativeVnCommandEvent) == 56, "ArkNativeVnCommandEvent 64-bit size lock");

/* v2.0 bootstrap ArkHostAPI & layered host ModBus service table size/offset locks (ADR-005) */
ARK_STATIC_ASSERT(sizeof(ArkHostAPI) == 152, "ArkHostAPI v2.0 bootstrap size lock (18 methods)");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, log) == 8, "ArkHostAPI::log offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, get_mod_id) == 16, "ArkHostAPI::get_mod_id offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, get_mod_data_dir) == 24, "ArkHostAPI::get_mod_data_dir offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, get_sandbox_mode) == 32, "ArkHostAPI::get_sandbox_mode offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, get_network_mode) == 40, "ArkHostAPI::get_network_mode offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, get_mods_root_dir) == 48, "ArkHostAPI::get_mods_root_dir offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, get_cache_dir) == 56, "ArkHostAPI::get_cache_dir offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, get_game_build_id) == 64, "ArkHostAPI::get_game_build_id offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, is_safe_mode) == 72, "ArkHostAPI::is_safe_mode offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, export_mod_api) == 80, "ArkHostAPI::export_mod_api offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, import_mod_api) == 88, "ArkHostAPI::import_mod_api offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, unexport_mod_api) == 96, "ArkHostAPI::unexport_mod_api offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, publish_mod_event) == 104, "ArkHostAPI::publish_mod_event offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, publish_binary_event) == 128, "ArkHostAPI::publish_binary_event offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostAPI, unsubscribe_binary_event) == 144, "ArkHostAPI v2.0 tail offset lock");

/* Layered host ModBus service table size & tail offset locks (6 tables) */
ARK_STATIC_ASSERT(sizeof(ArkVfsRewriteRuleSpec) == 72, "ArkVfsRewriteRuleSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkHostVfsAPI) == 96, "ArkHostVfsAPI v1.2 size lock");
ARK_STATIC_ASSERT(offsetof(ArkHostVfsAPI, unmount_scoped) == 40, "ArkHostVfsAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostVfsAPI, mount_directory_scoped) == 48, "ArkHostVfsAPI v1.1 mount_directory_scoped offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostVfsAPI, unmount_directory) == 56, "ArkHostVfsAPI v1.1 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostVfsAPI, add_rewrite_rule) == 64, "ArkHostVfsAPI v1.2 add_rewrite_rule offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostVfsAPI, list_assets) == 88, "ArkHostVfsAPI v1.2 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkHostLifecycleAPI) == 80, "ArkHostLifecycleAPI v1.1 size lock");
ARK_STATIC_ASSERT(offsetof(ArkHostLifecycleAPI, unsubscribe_frame_tick) == 56, "ArkHostLifecycleAPI v1.0 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkHostHookAPI) == 136, "ArkHostHookAPI v1.1 size lock");
ARK_STATIC_ASSERT(offsetof(ArkHostHookAPI, is_code_patching_available) == 120, "ArkHostHookAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostHookAPI, get_aot_bridge_status) == 128, "ArkHostHookAPI v1.1 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkHostBindingAPI) == 72, "ArkHostBindingAPI v1.1 size lock");
ARK_STATIC_ASSERT(offsetof(ArkHostBindingAPI, restore_code_patch) == 56, "ArkHostBindingAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostBindingAPI, query_class_metadata) == 64, "ArkHostBindingAPI v1.1 tail offset lock");
ARK_STATIC_ASSERT(sizeof(ArkHostBindingMetaAPI) == 24, "ArkHostBindingMetaAPI v1.0 size lock");
ARK_STATIC_ASSERT(sizeof(ArkBindingClassMetadata) == 32, "ArkBindingClassMetadata size lock");
ARK_STATIC_ASSERT(sizeof(ArkAotBridgeStatus) == 20, "ArkAotBridgeStatus size lock");

ARK_STATIC_ASSERT(sizeof(ArkHostLuaBridgeAPI) == 160, "ArkHostLuaBridgeAPI v1.0 size lock");
ARK_STATIC_ASSERT(offsetof(ArkHostLuaBridgeAPI, unregister_lua_hook_payload) == 152, "ArkHostLuaBridgeAPI v1.0 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkHostJsonAPI) == 104, "ArkHostJsonAPI v1.0 size lock");
ARK_STATIC_ASSERT(offsetof(ArkHostJsonAPI, parse) == 8, "ArkHostJsonAPI::parse offset lock");
ARK_STATIC_ASSERT(offsetof(ArkHostJsonAPI, escape_string) == 96, "ArkHostJsonAPI v1.0 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkCapabilitiesAPI) == 72, "ArkCapabilitiesAPI v1.0 size lock");
ARK_STATIC_ASSERT(offsetof(ArkCapabilitiesAPI, is_offline_sandbox_capability_id) == 64, "ArkCapabilitiesAPI v1.0 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkGameplayGaugeContext) == 20, "ArkGameplayGaugeContext 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkGameplayEligibilitySnapshot) == 320, "ArkGameplayEligibilitySnapshot 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkGameplayPreviewRequest) == 32, "ArkGameplayPreviewRequest 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkGameplayPreviewResult) == 296, "ArkGameplayPreviewResult 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkGameplayAPI) == 264, "ArkGameplayAPI v1.6 size lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayAPI, apply_chart_aff) == 48, "ArkGameplayAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayAPI, seek_to_ms) == 56, "ArkGameplayAPI::seek_to_ms offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayAPI, latch_chart_not_saved) == 64, "ArkGameplayAPI v1.1 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayAPI, set_hp) == 72, "ArkGameplayAPI v1.2 set_hp offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayAPI, remove_note_render_transform) == 152, "ArkGameplayAPI v1.2 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayAPI, prepare_segment) == 160, "ArkGameplayAPI v1.3 prepare_segment offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayAPI, set_timing_policy) == 168, "ArkGameplayAPI v1.3 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayAPI, set_no_fail) == 176, "ArkGameplayAPI v1.4 set_no_fail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayAPI, set_judgement_suppressed) == 200, "ArkGameplayAPI v1.4 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayAPI, get_gauge_context) == 208, "ArkGameplayAPI v1.5 get_gauge_context offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayAPI, clear_gauge_override) == 224, "ArkGameplayAPI v1.5 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayAPI, get_eligibility) == 232, "ArkGameplayAPI v1.6 get_eligibility offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayAPI, prepare_segment_strict) == 256, "ArkGameplayAPI v1.6 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkViewportRect) == 16, "ArkViewportRect size lock");
ARK_STATIC_ASSERT(sizeof(ArkGeometrySafeArea) == 16, "ArkGeometrySafeArea size lock");
ARK_STATIC_ASSERT(sizeof(ArkScreenPoint) == 8, "ArkScreenPoint size lock");
ARK_STATIC_ASSERT(sizeof(ArkFrameGeometry) == 304, "ArkFrameGeometry 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkGeometryAPI) == 176, "ArkGeometryAPI v1.1 size lock");
ARK_STATIC_ASSERT(offsetof(ArkGeometryAPI, unregister_track_mesh_3d) == 128, "ArkGeometryAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGeometryAPI, get_frame_geometry) == 136, "ArkGeometryAPI v1.1 get_frame_geometry offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGeometryAPI, unsubscribe_viewport_changed) == 168, "ArkGeometryAPI v1.1 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkChartTimeRange) == 8, "ArkChartTimeRange 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkAffSourceInfo) == 48, "ArkAffSourceInfo size lock");
ARK_STATIC_ASSERT(sizeof(ArkLogicArcTapInfo) == 24, "ArkLogicArcTapInfo 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkChartBuildCaps) == 16, "ArkChartBuildCaps size lock");
ARK_STATIC_ASSERT(sizeof(ArkLogicNoteInfo) == 64, "ArkLogicNoteInfo 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkLogicNoteInfo, logic_note) == 8, "ArkLogicNoteInfo::logic_note offset lock");
ARK_STATIC_ASSERT(offsetof(ArkLogicNoteInfo, parent_logic_arc) == 16, "ArkLogicNoteInfo::parent_logic_arc offset lock");
ARK_STATIC_ASSERT(sizeof(ArkLogicArcTapDetail) == 72, "ArkLogicArcTapDetail 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkLogicArcTapDetail, logic_arctap) == 8, "ArkLogicArcTapDetail::logic_arctap offset lock");
ARK_STATIC_ASSERT(offsetof(ArkLogicArcTapDetail, parent_logic_arc) == 16, "ArkLogicArcTapDetail::parent_logic_arc offset lock");
ARK_STATIC_ASSERT(sizeof(ArkChartPipelineAPI) == 240, "ArkChartPipelineAPI v1.4 size lock");
ARK_STATIC_ASSERT(offsetof(ArkChartPipelineAPI, register_aff_source_preprocessor) == 200, "ArkChartPipelineAPI v1.2 register_aff_source_preprocessor offset lock");
ARK_STATIC_ASSERT(offsetof(ArkChartPipelineAPI, get_logic_arctaps) == 208, "ArkChartPipelineAPI v1.3 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkChartPipelineAPI, get_build_caps) == 216, "ArkChartPipelineAPI v1.4 get_build_caps offset lock");
ARK_STATIC_ASSERT(offsetof(ArkChartPipelineAPI, get_logic_notes) == 224, "ArkChartPipelineAPI v1.4 get_logic_notes offset lock");
ARK_STATIC_ASSERT(offsetof(ArkChartPipelineAPI, get_logic_arctap_details) == 232, "ArkChartPipelineAPI v1.4 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkChartPipelineAPI, destroy_synthetic_ast) == 176, "ArkChartPipelineAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkChartPipelineAPI, register_aff_preprocessor) == 184, "ArkChartPipelineAPI v1.1 register_aff_preprocessor offset lock");
ARK_STATIC_ASSERT(offsetof(ArkChartPipelineAPI, register_sky_ranges) == 192, "ArkChartPipelineAPI v1.1 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkReplayJudgeEvent) == 36, "ArkReplayJudgeEvent 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkInputPipelineAPI) == 168, "ArkInputPipelineAPI v1.3 size lock");
ARK_STATIC_ASSERT(offsetof(ArkInputPipelineAPI, unregister_mod) == 112, "ArkInputPipelineAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkInputPipelineAPI, set_game_input_blocked) == 120, "ArkInputPipelineAPI v1.1 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkInputPipelineAPI, start_replay_playback) == 128, "ArkInputPipelineAPI v1.2 start_replay_playback offset lock");
ARK_STATIC_ASSERT(offsetof(ArkInputPipelineAPI, stop_replay_playback) == 144, "ArkInputPipelineAPI v1.2 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkInputPipelineAPI, set_playfield_participants) == 160, "ArkInputPipelineAPI v1.3 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkGraphicsMediaAPI) == 208, "ArkGraphicsMediaAPI v1.1 size lock");
ARK_STATIC_ASSERT(offsetof(ArkGraphicsMediaAPI, unregister_mod) == 176, "ArkGraphicsMediaAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGraphicsMediaAPI, get_capabilities_status) == 200, "ArkGraphicsMediaAPI v1.1 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkAxisLayoutSpec) == 40, "ArkAxisLayoutSpec size lock");
ARK_STATIC_ASSERT(sizeof(ArkAnchorLayoutSpec) == 24, "ArkAnchorLayoutSpec size lock");
ARK_STATIC_ASSERT(sizeof(ArkUiTextureMemoryStats) == 40, "ArkUiTextureMemoryStats size lock");
ARK_STATIC_ASSERT(sizeof(ArkUiDesignRect) == 16, "ArkUiDesignRect size lock");
ARK_STATIC_ASSERT(sizeof(ArkUiTreeAPI) == 648, "ArkUiTreeAPI v1.8 size lock");
ARK_STATIC_ASSERT(sizeof(ArkDispatchAPI) == 32, "ArkDispatchAPI v1.0 size lock");
ARK_STATIC_ASSERT(offsetof(ArkDispatchAPI, call) == 24, "ArkDispatchAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(sizeof(ArkEventV2API) == 32, "ArkEventV2API v1.0 size lock");
ARK_STATIC_ASSERT(offsetof(ArkEventV2API, publish) == 24, "ArkEventV2API v1.0 tail offset lock");
ARK_STATIC_ASSERT(sizeof(ArkShadowVTableAPI) == 56, "ArkShadowVTableAPI v1.2 size lock");
ARK_STATIC_ASSERT(offsetof(ArkShadowVTableAPI, unhook) == 24, "ArkShadowVTableAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkShadowVTableAPI, canonical_vtable_of) == 32, "ArkShadowVTableAPI v1.1 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkShadowVTableAPI, hook_class_vslot_around) == 48, "ArkShadowVTableAPI v1.2 tail offset lock");
ARK_STATIC_ASSERT(sizeof(ArkVCallFrame) == 184, "ArkVCallFrame size lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, unregister_mod) == 176, "ArkUiTreeAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, get_visible_rect) == 184, "ArkUiTreeAPI v1.1 get_visible_rect offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, remove_handle_node) == 248, "ArkUiTreeAPI v1.1 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, create_container_handle) == 256, "ArkUiTreeAPI v1.2 create_container_handle offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, fx_move) == 440, "ArkUiTreeAPI v1.2 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, get_by_id) == 448, "ArkUiTreeAPI v1.3 get_by_id offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, update_layout) == 504, "ArkUiTreeAPI v1.3 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, get_or_create_field_blob) == 512, "ArkUiTreeAPI v1.4 field offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, erase_field_blob) == 520, "ArkUiTreeAPI v1.4 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, get_handle_text) == 528, "ArkUiTreeAPI v1.5 get_handle_text offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, get_texture_memory_stats) == 544, "ArkUiTreeAPI v1.5 get_texture_memory_stats offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, purge_unused_textures) == 560, "ArkUiTreeAPI v1.5 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, register_touch_button) == 568, "ArkUiTreeAPI v1.6 register_touch_button offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, set_game_input_blocked) == 616, "ArkUiTreeAPI v1.6 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, create_touch_region) == 624, "ArkUiTreeAPI v1.7 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, register_button_redirect) == 632, "ArkUiTreeAPI v1.8 register_button_redirect offset lock");
ARK_STATIC_ASSERT(offsetof(ArkUiTreeAPI, unregister_button_redirect) == 640, "ArkUiTreeAPI v1.8 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkLiveArtSpineSpec) == 72, "ArkLiveArtSpineSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkLiveArtAPI) == 184, "ArkLiveArtAPI v1.3 size lock");
ARK_STATIC_ASSERT(offsetof(ArkLiveArtAPI, unregister_mod) == 56, "ArkLiveArtAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkLiveArtAPI, trigger_motion) == 88, "ArkLiveArtAPI v1.1 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkLiveArtAPI, is_spine_ready) == 96, "ArkLiveArtAPI v1.2 is_spine_ready offset lock");
ARK_STATIC_ASSERT(offsetof(ArkLiveArtAPI, get_partner_instance_handle) == 168, "ArkLiveArtAPI v1.2 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkLiveArtAPI, get_instance_art_node) == 176, "ArkLiveArtAPI v1.3 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkModConsentStatus) == 860, "ArkModConsentStatus size lock");
ARK_STATIC_ASSERT(sizeof(ArkRuntimeServicesAPI) == 552, "ArkRuntimeServicesAPI v1.12 size lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, isolation_set_partner_catalog_active) == 544, "ArkRuntimeServicesAPI v1.12 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, manager_import_async) == 488, "ArkRuntimeServicesAPI v1.9 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, can_manage_device) == 496, "ArkRuntimeServicesAPI v1.10 authority offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, diagnostics_get_snapshot_json) == 504, "ArkRuntimeServicesAPI v1.10 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, audio_unload_sfx_file) == 512, "ArkRuntimeServicesAPI v1.11 audio_unload_sfx_file offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, isolation_set_custom_partner_active) == 536, "ArkRuntimeServicesAPI v1.11 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, audio_set_bgm_source_override) == 384, "ArkRuntimeServicesAPI v1.4 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, manager_get_crash_status) == 392, "ArkRuntimeServicesAPI v1.5 manager_get_crash_status offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, manager_reload_all) == 416, "ArkRuntimeServicesAPI v1.5 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, settings_ui_refresh) == 424, "ArkRuntimeServicesAPI v1.6 settings_ui_refresh offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, settings_ui_close) == 440, "ArkRuntimeServicesAPI v1.6 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, pause_remove_timeline_button) == 456, "ArkRuntimeServicesAPI v1.7 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, settings_mod_get_option) == 464, "ArkRuntimeServicesAPI v1.8 settings_mod_get_option offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, settings_mod_get_float) == 472, "ArkRuntimeServicesAPI v1.8 settings_mod_get_float offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, settings_mod_set_option) == 480, "ArkRuntimeServicesAPI v1.8 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, destroy_game_std_string) == 200, "ArkRuntimeServicesAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, registry_has_capability) == 208, "ArkRuntimeServicesAPI v1.1 registry_has_capability offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, registry_list_capabilities) == 232, "ArkRuntimeServicesAPI v1.1 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, binding_has_code_patch) == 240, "ArkRuntimeServicesAPI v1.2 binding_has_code_patch offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, binding_restore_code_patch) == 256, "ArkRuntimeServicesAPI v1.2 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, settings_register_slider) == 264, "ArkRuntimeServicesAPI v1.3 settings_register_slider offset lock");
ARK_STATIC_ASSERT(offsetof(ArkRuntimeServicesAPI, catalog_reload) == 376, "ArkRuntimeServicesAPI v1.3 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkLiveSongSpec) == 88, "ArkLiveSongSpec v1.0 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkLiveCatalogAPI) == 232, "ArkLiveCatalogAPI v1.3 size lock");
ARK_STATIC_ASSERT(offsetof(ArkLiveCatalogAPI, unregister_mod) == 104, "ArkLiveCatalogAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkLiveCatalogAPI, hot_unregister_songs_batch) == 120, "ArkLiveCatalogAPI v1.1 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkLiveCatalogAPI, hot_unregister_pack) == 128, "ArkLiveCatalogAPI v1.2 hot_unregister_pack offset lock");
ARK_STATIC_ASSERT(offsetof(ArkLiveCatalogAPI, set_pack_cover) == 152, "ArkLiveCatalogAPI v1.2 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkLiveCatalogAPI, get_catalog_revision) == 160, "ArkLiveCatalogAPI v1.3 get_catalog_revision offset lock");
ARK_STATIC_ASSERT(offsetof(ArkLiveCatalogAPI, reclaim_retired_resources) == 224, "ArkLiveCatalogAPI v1.3 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkFormFieldSpec) == 40, "ArkFormFieldSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkImageProcessSpec) == 64, "ArkImageProcessSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkPlaceholderCoverSpec) == 72, "ArkPlaceholderCoverSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkSafeAreaInsets) == 16, "ArkSafeAreaInsets size lock");
ARK_STATIC_ASSERT(sizeof(ArkPlatformCapabilities) == 56, "ArkPlatformCapabilities size lock");
ARK_STATIC_ASSERT(sizeof(ArkPlatformBridgeAPI) == 232, "ArkPlatformBridgeAPI v1.7 size lock");
ARK_STATIC_ASSERT(offsetof(ArkPlatformBridgeAPI, unregister_mod) == 104, "ArkPlatformBridgeAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPlatformBridgeAPI, show_form) == 112, "ArkPlatformBridgeAPI v1.1 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPlatformBridgeAPI, show_toast) == 120, "ArkPlatformBridgeAPI v1.2 show_toast offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPlatformBridgeAPI, render_placeholder_cover) == 136, "ArkPlatformBridgeAPI v1.2 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPlatformBridgeAPI, ed25519_verify_hex) == 144, "ArkPlatformBridgeAPI v1.3 ed25519_verify_hex offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPlatformBridgeAPI, repackage_and_install_update) == 192, "ArkPlatformBridgeAPI v1.3 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPlatformBridgeAPI, get_safe_area_insets) == 200, "ArkPlatformBridgeAPI v1.4 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPlatformBridgeAPI, export_file_to_directory) == 208, "ArkPlatformBridgeAPI v1.5 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPlatformBridgeAPI, get_capabilities) == 216, "ArkPlatformBridgeAPI v1.6 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPlatformBridgeAPI, create_zip_secure) == 224, "ArkPlatformBridgeAPI v1.7 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkI18nThemeAPI) == 96, "ArkI18nThemeAPI v1.0 size lock");
ARK_STATIC_ASSERT(offsetof(ArkI18nThemeAPI, unregister_mod) == 88, "ArkI18nThemeAPI tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkPartnerDisplayInfo) == 788, "ArkPartnerDisplayInfo 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkPartnerTransformSpec) == 20, "ArkPartnerTransformSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkPartnerGlobalToggles) == 12, "ArkPartnerGlobalToggles 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkPartnerSkillEventContext) == 104, "ArkPartnerSkillEventContext 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkPartnerSkillV2Spec) == 56, "ArkPartnerSkillV2Spec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkPartnerSkillAPI) == 312, "ArkPartnerSkillAPI v1.2 size lock");
ARK_STATIC_ASSERT(offsetof(ArkPartnerSkillAPI, unregister_mod) == 88, "ArkPartnerSkillAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPartnerSkillAPI, get_active_world_step_multiplier) == 96, "ArkPartnerSkillAPI v1.1 get_active_world_step_multiplier offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPartnerSkillAPI, get_selected_custom_display) == 112, "ArkPartnerSkillAPI v1.1 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPartnerSkillAPI, create_partner_json) == 120, "ArkPartnerSkillAPI v1.2 create_partner_json offset lock");
ARK_STATIC_ASSERT(offsetof(ArkPartnerSkillAPI, import_partner_archive) == 304, "ArkPartnerSkillAPI v1.2 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkModesAPI) == 136, "ArkModesAPI v1.2 size lock");
ARK_STATIC_ASSERT(offsetof(ArkModesAPI, unregister_mod) == 104, "ArkModesAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkModesAPI, visit_active_modifiers) == 112, "ArkModesAPI v1.1 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkModesAPI, end_replay_modifiers) == 128, "ArkModesAPI v1.2 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkReplayAPI) == 152, "ArkReplayAPI v1.0 size lock");
ARK_STATIC_ASSERT(offsetof(ArkReplayAPI, unregister_mod) == 144, "ArkReplayAPI tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkStoryVnAPI) == 104, "ArkStoryVnAPI v1.1 size lock");
ARK_STATIC_ASSERT(offsetof(ArkStoryVnAPI, get_status) == 72, "ArkStoryVnAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkStoryVnAPI, register_vn_script_override) == 96, "ArkStoryVnAPI v1.1 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkScenecontrolAPI) == 96, "ArkScenecontrolAPI v1.0 size lock");
ARK_STATIC_ASSERT(offsetof(ArkScenecontrolAPI, unregister_mod) == 88, "ArkScenecontrolAPI v1.0 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkNetHeader) == 16, "ArkNetHeader 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkNetRequestSpec) == 96, "ArkNetRequestSpec 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkNetRequestSpec, download_path) == 80, "ArkNetRequestSpec::download_path offset lock");
ARK_STATIC_ASSERT(sizeof(ArkNetResponseView) == 80, "ArkNetResponseView 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkNetAPI) == 104, "ArkNetAPI v1.0 size lock");
ARK_STATIC_ASSERT(offsetof(ArkNetAPI, unregister_mod) == 96, "ArkNetAPI v1.0 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkDiagnosticsAPI) == 80, "ArkDiagnosticsAPI v1.1 size lock");
ARK_STATIC_ASSERT(offsetof(ArkDiagnosticsAPI, queue_crash_report) == 48, "ArkDiagnosticsAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkDiagnosticsAPI, export_logs_to_dir) == 56, "ArkDiagnosticsAPI v1.1 export_logs_to_dir offset lock");
ARK_STATIC_ASSERT(offsetof(ArkDiagnosticsAPI, get_export_dir) == 72, "ArkDiagnosticsAPI v1.1 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkUpdaterAPI) == 64, "ArkUpdaterAPI v1.0 size lock");
ARK_STATIC_ASSERT(offsetof(ArkUpdaterAPI, cleanup_temp_packages) == 56, "ArkUpdaterAPI v1.0 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkWebViewStatus) == 16, "ArkWebViewStatus size lock");
ARK_STATIC_ASSERT(sizeof(ArkWebViewOpenSpec) == 72, "ArkWebViewOpenSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkWebViewOpenSpecV2) == 80, "ArkWebViewOpenSpecV2 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkWebViewCallbacks) == 48, "ArkWebViewCallbacks 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkWebViewAPI) == 104, "ArkWebViewAPI v1.1 size lock");
ARK_STATIC_ASSERT(offsetof(ArkWebViewAPI, unregister_mod) == 88, "ArkWebViewAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkWebViewAPI, open_v2) == 96, "ArkWebViewAPI v1.1 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkAudioBgmCommand) == 40, "ArkAudioBgmCommand 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioSfxCommand) == 40, "ArkAudioSfxCommand 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioSourceOverrideSpec) == 48, "ArkAudioSourceOverrideSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioWaveformRequest) == 80, "ArkAudioWaveformRequest 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioWaveformResult) == 184, "ArkAudioWaveformResult 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkAudioWaveformResult, bins) == 40, "ArkAudioWaveformResult::bins offset lock");
ARK_STATIC_ASSERT(sizeof(ArkAudioAPI) == 168, "ArkAudioAPI v1.1 size lock");
ARK_STATIC_ASSERT(offsetof(ArkAudioAPI, unsubscribe_audio_state) == 128, "ArkAudioAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkAudioAPI, acquire_bgm_fft) == 136, "ArkAudioAPI v1.1 acquire_bgm_fft offset lock");
ARK_STATIC_ASSERT(offsetof(ArkAudioAPI, get_bgm_dsp_time_ms) == 160, "ArkAudioAPI v1.1 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkTimingAPI) == 104, "ArkTimingAPI v1.0 size lock");
ARK_STATIC_ASSERT(offsetof(ArkTimingAPI, seek) == 96, "ArkTimingAPI v1.0 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkSceneSnapshot) == 408, "ArkSceneSnapshot 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkSceneSnapshot, name) == 87, "ArkSceneSnapshot::name offset lock");
ARK_STATIC_ASSERT(sizeof(ArkSceneMount) == 32, "ArkSceneMount 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkSceneAPI) == 104, "ArkSceneAPI v1.0 size lock");
ARK_STATIC_ASSERT(offsetof(ArkSceneAPI, subscribe_mount_lost) == 96, "ArkSceneAPI v1.0 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkSongSelection) == 312, "ArkSongSelection 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkSongSelectFilter) == 412, "ArkSongSelectFilter 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkSongSelectSort) == 12, "ArkSongSelectSort 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkSelectionPage) == 40, "ArkSelectionPage 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkSongRow) == 1300, "ArkSongRow 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkPackRow) == 408, "ArkPackRow 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkSongLaunchSpec) == 104, "ArkSongLaunchSpec 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkSongLaunchStatus) == 592, "ArkSongLaunchStatus 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkSongSelectAPI) == 152, "ArkSongSelectAPI v1.0 size lock");
ARK_STATIC_ASSERT(offsetof(ArkSongSelectAPI, get_last_launch_id) == 144, "ArkSongSelectAPI v1.0 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkNativeTargetState) == 80, "ArkNativeTargetState 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkNativeTargetState, text_utf8) == 64, "ArkNativeTargetState::text_utf8 offset lock");
ARK_STATIC_ASSERT(sizeof(ArkVideoBgState) == 32, "ArkVideoBgState 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkVideoBgState, source_ms) == 8, "ArkVideoBgState::source_ms offset lock");
ARK_STATIC_ASSERT(sizeof(ArkGameplayVisualsAPI) == 176, "ArkGameplayVisualsAPI v1.2 size lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayVisualsAPI, unregister_mod) == 80, "ArkGameplayVisualsAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayVisualsAPI, attach_native_visual_target) == 88, "ArkGameplayVisualsAPI v1.1 attach_native_visual_target offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayVisualsAPI, release_native_visual_targets) == 128, "ArkGameplayVisualsAPI v1.1 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayVisualsAPI, attach_video_background) == 136, "ArkGameplayVisualsAPI v1.2 attach_video_background offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGameplayVisualsAPI, inspect_active_anomaly) == 168, "ArkGameplayVisualsAPI v1.2 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkChartBuildPaletteDesc) == 24, "ArkChartBuildPaletteDesc 64-bit size lock");
ARK_STATIC_ASSERT(sizeof(ArkNoteGroupRenderAPI) == 80, "ArkNoteGroupRenderAPI v1.1 size lock");
ARK_STATIC_ASSERT(offsetof(ArkNoteGroupRenderAPI, unregister_mod) == 64, "ArkNoteGroupRenderAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkNoteGroupRenderAPI, stage_chart_build_palette) == 72, "ArkNoteGroupRenderAPI v1.1 tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkRichTextDesc) == 72, "ArkRichTextDesc 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkRichTextDesc, text_revision) == 32, "ArkRichTextDesc::text_revision offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGraphicsPostAPI, post_attach_with_filters) == 240, "ArkGraphicsPostAPI v1.2 prefix lock");
ARK_STATIC_ASSERT(sizeof(ArkGraphicsPostAPI) == 248, "ArkGraphicsPostAPI v1.3 size lock");
ARK_STATIC_ASSERT(offsetof(ArkGraphicsPostAPI, unregister_mod) == 176, "ArkGraphicsPostAPI v1.0 tail offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGraphicsPostAPI, post_attach) == 184, "ArkGraphicsPostAPI v1.1 post_attach offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGraphicsPostAPI, post_release) == 200, "ArkGraphicsPostAPI v1.1 post_release offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGraphicsPostAPI, set_handle_color) == 208, "ArkGraphicsPostAPI v1.1 set_handle_color offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGraphicsPostAPI, set_node_grab_pass_enabled) == 216, "ArkGraphicsPostAPI v1.1 set_node_grab_pass_enabled offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGraphicsPostAPI, get_renderer_generation) == 224, "ArkGraphicsPostAPI v1.1 get_renderer_generation offset lock");
ARK_STATIC_ASSERT(offsetof(ArkGraphicsPostAPI, set_node_order) == 232, "ArkGraphicsPostAPI v1.2 optional order tail offset lock");

ARK_STATIC_ASSERT(sizeof(ArkChartIgnoreMirrorDesc) == 24, "ArkChartIgnoreMirrorDesc 64-bit size lock");
ARK_STATIC_ASSERT(offsetof(ArkChartIgnoreMirrorDesc, song_id) == 16, "ArkChartIgnoreMirrorDesc::song_id offset lock");
ARK_STATIC_ASSERT(sizeof(ArkInputJudgeExtAPI) == 88, "ArkInputJudgeExtAPI v1.0 size lock");
ARK_STATIC_ASSERT(offsetof(ArkInputJudgeExtAPI, get_capabilities) == 8, "ArkInputJudgeExtAPI::get_capabilities offset lock");
ARK_STATIC_ASSERT(offsetof(ArkInputJudgeExtAPI, set_group_judge_transform) == 48, "ArkInputJudgeExtAPI::set_group_judge_transform offset lock");
ARK_STATIC_ASSERT(offsetof(ArkInputJudgeExtAPI, stage_chart_ignore_mirror) == 56, "ArkInputJudgeExtAPI::stage_chart_ignore_mirror offset lock");
ARK_STATIC_ASSERT(offsetof(ArkInputJudgeExtAPI, subscribe_post_judgement_stream) == 64, "ArkInputJudgeExtAPI::subscribe_post_judgement_stream offset lock");
ARK_STATIC_ASSERT(offsetof(ArkInputJudgeExtAPI, unregister_mod) == 80, "ArkInputJudgeExtAPI v1.0 tail offset lock");
#endif /* UINTPTR_MAX == UINT64_MAX */

#undef ARK_ASSERT_API_TABLE_HEADER
#undef ARK_STATIC_ASSERT

#endif /* ARK_ABI_ASSERTIONS_H */
