/* Pure C11 translation unit verifying every public sdk/c_api header compiles cleanly
 * in strict C11 mode and passes every compile-time ABI layout lock. */
#include "ark_abi_assertions.h"

uint32_t ark_c11_abi_smoke_check(const ArkHostAPI* host) {
    if (!host) return 0u;
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, get_mod_id)) return 0u;
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, get_network_mode)) return 0u;
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, is_safe_mode)) return 0u;
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api)) return 0u;
    if (!ARK_API_HAS_FIELD(host, ArkHostAPI, unsubscribe_binary_event)) return 0u;
    return host->api_version;
}

uint32_t ark_c11_layered_host_abi_smoke_check(const ArkHostVfsAPI* vfs_api,
                                              const ArkHostLifecycleAPI* lifecycle_api,
                                              const ArkHostHookAPI* hook_api,
                                              const ArkHostBindingAPI* binding_api,
                                              const ArkHostLuaBridgeAPI* lua_bridge_api,
                                              const ArkCapabilitiesAPI* cap_api) {
    if (vfs_api && !ARK_API_HAS_FIELD(vfs_api, ArkHostVfsAPI, unmount_scoped)) return 0u;
    if (lifecycle_api && !ARK_API_HAS_FIELD(lifecycle_api, ArkHostLifecycleAPI, unsubscribe_frame_tick)) return 0u;
    if (hook_api && !ARK_API_HAS_FIELD(hook_api, ArkHostHookAPI, is_code_patching_available)) return 0u;
    if (binding_api && !ARK_API_HAS_FIELD(binding_api, ArkHostBindingAPI, restore_code_patch)) return 0u;
    if (lua_bridge_api && !ARK_API_HAS_FIELD(lua_bridge_api, ArkHostLuaBridgeAPI, unregister_lua_hook_payload)) return 0u;
    if (cap_api && !ARK_API_HAS_FIELD(cap_api, ArkCapabilitiesAPI, is_offline_sandbox_capability_id)) return 0u;
    return ARK_CAPABILITIES_API_VERSION;
}

uint32_t ark_c11_phase2_visuals_abi_smoke_check(const ArkGameplayVisualsAPI* visuals_api,
                                                const ArkNoteGroupRenderAPI* notegroup_api) {
    if (visuals_api && !ARK_API_HAS_FIELD(visuals_api, ArkGameplayVisualsAPI, unregister_mod)) return 0u;
    if (visuals_api && !ARK_API_HAS_FIELD(visuals_api, ArkGameplayVisualsAPI, release_native_visual_targets)) return 0u;
    if (visuals_api && !ARK_API_HAS_FIELD(visuals_api, ArkGameplayVisualsAPI, attach_video_background)) return 0u;
    if (visuals_api && !ARK_API_HAS_FIELD(visuals_api, ArkGameplayVisualsAPI, inspect_active_anomaly)) return 0u;
    if (notegroup_api && !ARK_API_HAS_FIELD(notegroup_api, ArkNoteGroupRenderAPI, unregister_mod)) return 0u;
    if (notegroup_api && !ARK_API_HAS_FIELD(notegroup_api, ArkNoteGroupRenderAPI, stage_chart_build_palette)) return 0u;
    return ARK_GAMEPLAY_VISUALS_API_VERSION | ARK_NOTE_GROUP_RENDER_API_VERSION;
}

uint32_t ark_c11_phase3_graphics_post_abi_smoke_check(const ArkGraphicsPostAPI* post_api) {
    if (post_api && !ARK_API_HAS_FIELD(post_api, ArkGraphicsPostAPI, rasterize_rich_text_to_sprite)) return 0u;
    if (post_api && !ARK_API_HAS_FIELD(post_api, ArkGraphicsPostAPI, unregister_mod)) return 0u;
    if (post_api && !ARK_API_HAS_FIELD(post_api, ArkGraphicsPostAPI, post_release)) return 0u;
    if (post_api && !ARK_API_HAS_FIELD(post_api, ArkGraphicsPostAPI, set_handle_color)) return 0u;
    if (post_api && !ARK_API_HAS_FIELD(post_api, ArkGraphicsPostAPI, get_renderer_generation)) return 0u;
    return ARK_GRAPHICS_POST_API_VERSION;
}

uint32_t ark_c11_phase4_audio_fft_abi_smoke_check(const ArkAudioAPI* audio_api) {
    if (audio_api && !ARK_API_HAS_FIELD(audio_api, ArkAudioAPI, unsubscribe_audio_state)) return 0u;
    if (audio_api && !ARK_API_HAS_FIELD(audio_api, ArkAudioAPI, acquire_bgm_fft)) return 0u;
    if (audio_api && !ARK_API_HAS_FIELD(audio_api, ArkAudioAPI, get_bgm_dsp_time_ms)) return 0u;
    return ARK_AUDIO_API_VERSION;
}

uint32_t ark_c11_aff_source_abi_smoke_check(const ArkChartPipelineAPI* api) {
    return api && ARK_API_HAS_FIELD(api, ArkChartPipelineAPI, register_aff_source_preprocessor);
}

uint32_t ark_c11_input_judge_ext_abi_smoke_check(const ArkInputJudgeExtAPI* api) {
    if (api && !ARK_API_HAS_FIELD(api, ArkInputJudgeExtAPI, get_capabilities)) return 0u;
    if (api && !ARK_API_HAS_FIELD(api, ArkInputJudgeExtAPI, set_input_lane_range)) return 0u;
    if (api && !ARK_API_HAS_FIELD(api, ArkInputJudgeExtAPI, set_group_judge_transform)) return 0u;
    if (api && !ARK_API_HAS_FIELD(api, ArkInputJudgeExtAPI, stage_chart_ignore_mirror)) return 0u;
    if (api && !ARK_API_HAS_FIELD(api, ArkInputJudgeExtAPI, subscribe_post_judgement_stream)) return 0u;
    if (api && !ARK_API_HAS_FIELD(api, ArkInputJudgeExtAPI, unregister_mod)) return 0u;
    return ARK_INPUT_JUDGE_EXT_API_VERSION;
}
