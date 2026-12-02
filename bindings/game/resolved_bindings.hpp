#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "ark/core/hal.hpp"

namespace ark::core {
struct BindingProfile;
} // namespace ark::core

namespace ark::bindings {

/**
 * Immutable runtime layout table materialized once at startup from `core::BindingProfile`.
 *
 * Every struct offset, size/stride, vtable slot index, expected slot count, and non-function data
 * RVA is resolved from the active profile (with compiled baseline defaults in `targets.hpp` and
 * `node_abi.hpp` serving solely as schema fallbacks). Runtime services and typed Native Views read
 * plain integer members from this struct with zero hash lookups on hot paths, so updating an
 * external `.profile.json` takes effect immediately without recompiling.
 */
struct ResolvedBindings {
    struct AppDelegateLayout {
        size_t did_finish_launching_slot = 0;
        size_t did_enter_background_slot = 0;
        size_t will_enter_foreground_slot = 0;
        size_t init_gl_context_attrs_slot = 0;
        size_t expected_slot_count = 0;
    };

    struct FileUtilsLayout {
        size_t purge_cached_entries_slot = 0;
        size_t get_string_from_file_slot = 0;
        size_t get_data_from_file_slot = 0;
        size_t get_contents_slot = 0;
        size_t get_file_data_slot = 0;
        size_t full_path_for_filename_slot = 0;
        size_t get_writable_path_slot = 0;
        size_t is_absolute_path_slot = 0;
        size_t init_slot = 0;
        size_t is_file_exist_internal_slot = 0;
        size_t is_directory_exist_internal_slot = 0;
        size_t expected_slot_count = 0;
    };

    struct CocosNodeLayout {
        // Offsets
        size_t ref_count_offset = 0;
        size_t rotation_3d_offset = 0;
        size_t scale_x_offset = 0;
        size_t scale_y_offset = 0;
        size_t scale_z_offset = 0;
        size_t position_offset = 0;
        size_t position_z_offset = 0;
        size_t skew_x_offset = 0;
        size_t skew_y_offset = 0;
        size_t anchor_in_points_offset = 0;
        size_t anchor_point_offset = 0;
        size_t content_size_offset = 0;
        size_t children_ptr_offset = 0;
        size_t parent_offset = 0;
        size_t tag_offset = 0;
        size_t name_offset = 0;
        size_t gl_program_state_offset = 0;
        size_t visible_offset = 0;
        size_t ignore_anchor_point_offset = 0;
        size_t displayed_opacity_offset = 0;
        size_t real_opacity_offset = 0;
        size_t displayed_color_offset = 0;
        size_t real_color_offset = 0;
        size_t cascade_color_offset = 0;
        size_t cascade_opacity_offset = 0;
        size_t camera_mask_offset = 0;

        // VTable slots
        size_t expected_slot_count = 0;
        size_t set_local_z_order_slot = 0;
        size_t get_local_z_order_slot = 0;
        size_t set_global_z_order_slot = 0;
        size_t set_scale_x_slot = 0;
        size_t get_scale_x_slot = 0;
        size_t set_scale_y_slot = 0;
        size_t get_scale_y_slot = 0;
        size_t set_scale_z_slot = 0;
        size_t get_scale_z_slot = 0;
        size_t set_scale_slot = 0;
        size_t set_scale_xy_slot = 0;
        size_t set_position_slot = 0;
        size_t set_position_x_slot = 0;
        size_t get_position_x_slot = 0;
        size_t set_position_y_slot = 0;
        size_t get_position_y_slot = 0;
        size_t set_position_3d_slot = 0;
        size_t set_skew_x_slot = 0;
        size_t get_skew_x_slot = 0;
        size_t set_skew_y_slot = 0;
        size_t get_skew_y_slot = 0;
        size_t set_anchor_point_slot = 0;
        size_t set_content_size_slot = 0;
        size_t set_visible_slot = 0;
        size_t is_visible_slot = 0;
        size_t set_rotation_slot = 0;
        size_t get_rotation_slot = 0;
        size_t set_rotation_3d_slot = 0;
        size_t get_rotation_3d_slot = 0;
        size_t set_ignore_anchor_slot = 0;
        size_t is_ignore_anchor_slot = 0;
        size_t add_child_slot = 0;
        size_t add_child_z_order_slot = 0;
        size_t get_child_by_tag_slot = 0;
        size_t get_child_by_name_slot = 0;
        size_t get_children_slot = 0;
        size_t get_children_count_slot = 0;
        size_t get_parent_slot = 0;
        size_t remove_from_parent_slot = 0;
        size_t remove_with_cleanup_slot = 0;
        size_t remove_child_slot = 0;
        size_t remove_all_children_slot = 0;
        size_t remove_all_cleanup_slot = 0;
        size_t get_tag_slot = 0;
        size_t set_tag_slot = 0;
        size_t get_name_slot = 0;
        size_t set_name_slot = 0;
        size_t set_gl_program_slot = 0;
        size_t on_enter_slot = 0;
        size_t on_enter_trans_finish_slot = 0;
        size_t on_exit_slot = 0;
        size_t on_exit_trans_start_slot = 0;
        size_t cleanup_slot = 0;
        size_t visit_slot = 0;
        size_t update_slot = 0;
        size_t set_node_to_parent_transform_slot = 0;
        size_t get_node_to_world_transform_slot = 0;
        size_t get_opacity_slot = 0;
        size_t get_displayed_opacity_slot = 0;
        size_t set_opacity_slot = 0;
        size_t is_cascade_opacity_slot = 0;
        size_t set_cascade_opacity_slot = 0;
        size_t get_color_slot = 0;
        size_t get_displayed_color_slot = 0;
        size_t set_color_slot = 0;
        size_t is_cascade_color_slot = 0;
        size_t set_cascade_color_slot = 0;
        size_t set_camera_mask_slot = 0;
        size_t init_slot = 0;
    };

    struct CocosWidgetLayout {
        size_t set_enabled_slot = 0;
        size_t set_touch_enabled_slot = 0;
        size_t is_touch_enabled_slot = 0;
        size_t set_swallow_touches_slot = 0;
        size_t is_swallow_touches_slot = 0;
        size_t create_clone_instance_slot = 0;
        size_t copy_special_properties_slot = 0;
        size_t enabled_offset = 0;
        size_t ignore_content_adapt_offset = 0;
        size_t custom_size_width_offset = 0;
        size_t custom_size_height_offset = 0;
        size_t touch_enabled_offset = 0;
        size_t swallow_touches_offset = 0;
        size_t text_font_name_offset = 0;
        size_t text_font_size_offset = 0;
        size_t text_label_renderer_offset = 0;
        size_t text_type_offset = 0;
        size_t button_title_renderer_offset = 0;
        size_t label_current_type_offset = 0;
        size_t label_set_system_font_size_slot = 0;
        size_t label_request_system_font_refresh_slot = 0;

        size_t set_clipping_enabled_slot = 0;
        size_t is_clipping_enabled_slot = 0;
        size_t set_layout_type_slot = 0;
        size_t get_layout_type_slot = 0;
        size_t force_do_layout_slot = 0;
    };

    struct DirectorLayout {
        size_t open_gl_view_offset = 0;
        size_t running_scene_offset = 0;
        size_t next_scene_offset = 0;
        size_t send_cleanup_to_scene_offset = 0;
        size_t scenes_stack_begin_offset = 0;
        size_t scenes_stack_end_offset = 0;

        size_t expected_slot_count = 0;
        size_t main_loop_slot = 0;

        size_t scene_alloc_size = 0;
        size_t start_scene_alloc_size = 0;
        size_t scene_init_slot = 0;
    };

    struct GLViewLayout {
        size_t expected_slot_count = 0;
        size_t get_design_resolution_size_slot = 0;
        size_t handle_touches_begin_slot = 0;
        size_t handle_touches_move_slot = 0;
        size_t handle_touches_end_slot = 0;
        size_t handle_touches_cancel_slot = 0;

        size_t surface_width_offset = 0;
        size_t surface_height_offset = 0;
        size_t design_width_offset = 0;
        size_t design_height_offset = 0;
        size_t viewport_x_offset = 0;
        size_t viewport_y_offset = 0;
        size_t viewport_width_offset = 0;
        size_t viewport_height_offset = 0;
        size_t scale_x_offset = 0;
        size_t scale_y_offset = 0;
        size_t resolution_policy_offset = 0;
    };

    struct DrawNodeLayout {
        size_t buffer_capacity_offset = 0;
        size_t buffer_count_offset = 0;
        size_t buffer_ptr_offset = 0;
        size_t dirty_offset = 0;
    };

    struct CameraLayout {
        size_t camera_controller_camera_ptr_offset = 0;
        size_t projection_mat4_offset = 0;
        size_t view_mat4_offset = 0;
        size_t view_projection_mat4_offset = 0;
        size_t view_projection_dirty_offset = 0;
        size_t camera_flag_offset = 0;
    };

    struct AudioLayout {
        uintptr_t game_manager_global_rva = 0;
        size_t audio_manager_field_offset = 0;
        size_t audio_provider_field_offset = 0;
        size_t audio_provider_channel_group_offset = 0;
        int default_click_sfx_id = 13;

        size_t fmod_channel_vector_offset = 0;
        size_t fmod_channel_record_size = 0;
        size_t fmod_channel_in_record_offset = 0;
        size_t fmod_get_position_code_offset = 0;
        size_t fmod_scheduled_voice_vector_offset = 0;
        size_t fmod_scheduled_voice_record_size = 0;
        size_t fmod_scheduled_voice_sound_offset = 0;
        size_t fmod_scheduled_voice_channel_offset = 0;
        std::array<uint8_t, 28> fmod_get_position_code{};
    };

    struct GameplayLayout {
        // GameScene slots & delegate
        size_t game_scene_expected_slots = 0;
        size_t game_scene_on_enter_slot = 0;
        size_t game_scene_on_exit_slot = 0;
        size_t game_scene_visit_slot = 0;
        size_t game_scene_update_slot = 0;
        size_t game_scene_init_slot = 0;
        size_t game_scene_set_paused_slot = 0;
        size_t game_scene_special_mod_slot = 0;
        size_t game_scene_is_finished_slot = 0;
        size_t game_scene_quit_requested_slot = 0;
        size_t game_scene_note_event_slot = 0;
        size_t game_scene_note_judged_slot = 0;
        size_t game_scene_finish_slot = 0;
        ptrdiff_t game_model_delegate_offset = 0;
        size_t model_delegate_note_missed_slot = 0;
        size_t model_delegate_note_judged_slot = 0;

        // PauseLayer / MainMenuScene
        size_t pause_layer_expected_slots = 0;
        size_t pause_layer_create_overlay_slot = 0;
        size_t pause_layer_overlay_root_offset = 0;
        size_t main_menu_customize_button_offset = 0;

        // GameScene member offsets
        size_t game_scene_visual_handler_offset = 0;
        size_t game_scene_special_modifier_offset = 0;
        size_t game_scene_game_mode_offset = 0;
        size_t game_scene_song_ptr_offset = 0;
        size_t game_scene_difficulty_offset = 0;
        size_t game_scene_gauge_type_offset = 0;
        size_t game_scene_character_ability_offset = 0;
        size_t game_scene_flag_344_offset = 0;
        size_t game_scene_flag_348_offset = 0;
        size_t game_scene_initial_hp_offset = 0;
        size_t game_scene_replay_cursor_obj_offset = 0;
        size_t game_scene_track_layer_offset = 0;
        size_t game_scene_background_layer_offset = 0;
        size_t game_scene_ui_layer_offset = 0;
        size_t game_scene_screen_fx_host_offset = 0;
        size_t game_scene_game_model_offset = 0;
        size_t game_scene_logic_chart_offset = 0;
        size_t game_scene_is_finished_offset = 0;
        size_t game_scene_no_fail_offset = 0;
        size_t arc_segment_start_position_offset = 0;
        size_t game_scene_is_paused_offset = 0;
        size_t game_scene_mid_start_ms_offset = 0;
        size_t game_scene_flag_4b8_offset = 0;
        size_t game_scene_override_speed_int_offset = 0;
        size_t game_scene_size_bytes = 0;

        // UILayer / GameBackground / TrackBase / BackgroundImage / Sprite
        size_t ui_layer_song_offset = 0;
        size_t ui_layer_difficulty_offset = 0;
        size_t ui_layer_pause_button_offset = 0;
        size_t background_hp_bar_offset = 0;
        size_t track_base_sprite_offset = 0;
        size_t background_image_sprite_offset = 0;
        size_t sprite_quad_offset = 0;

        // VisualControlHandler
        size_t visual_handler_game_model_offset = 0;
        size_t visual_handler_camera_ctrl_offset = 0;
        size_t visual_handler_track_layer_offset = 0;
        size_t visual_handler_logic_chart_offset = 0;
        size_t visual_handler_track_alpha_offset = 0;

        // Timed visual replay queue
        size_t replay_queue_vec_begin_offset = 0;
        size_t replay_queue_vec_end_offset = 0;
        size_t replay_queue_cursor_offset = 0;
        size_t replay_queue_entry_stride = 0;

        // TrackLayer
        size_t track_layer_size_bytes = 0;
        size_t track_layer_camera_offset = 0;
        size_t track_layer_flag_3c0_offset = 0;
        size_t track_layer_tail_3c4_offset = 0;

        // GameModel
        size_t game_camera_controller_offset = 0;
        size_t game_logic_chart_offset = 0;
        size_t game_timeline_offset = 0;
        size_t game_state_offset = 0;
        size_t game_delegate_offset = 0;
        size_t game_current_effective_bpm_offset = 0;
        size_t game_current_raw_bpm_offset = 0;
        size_t game_enwiden_cam_start_ms_offset = 0;
        size_t game_enwiden_cam_enable_offset = 0;
        size_t game_enwiden_cam_dur_ms_offset = 0;
        size_t game_enwiden_cam_factor_offset = 0;
        size_t game_enwiden_cam_prev_factor_offset = 0;
        size_t game_enwiden_lane_start_ms_offset = 0;
        size_t game_enwiden_lane_enable_offset = 0;
        size_t game_enwiden_lane_dur_ms_offset = 0;
        size_t game_extra_lanes_alpha_offset = 0;
        size_t game_flag_78_offset = 0;
        size_t game_notes_vector_begin_offset = 0;
        size_t game_notes_vector_end_offset = 0;
        size_t game_active_touches_begin_offset = 0;
        size_t game_active_touches_end_offset = 0;
        size_t game_active_touch_stride = 0;
        size_t game_active_touch_ptr_offset = 0;
        size_t game_active_touch_alive_offset = 0;
        size_t game_is_paused_offset = 0;
        size_t game_input_bypass_offset = 0;
        size_t game_flag_13d_offset = 0;

        // Cocos2d::Touch
        size_t cocos_touch_id_offset = 0;
        size_t cocos_touch_point_x_offset = 0;
        size_t cocos_touch_point_y_offset = 0;

        // LogicChart & Timing
        size_t logic_chart_parse_aff_slot = 0;
        size_t logic_chart_song_id_ptr_offset = 0;
        size_t logic_chart_all_notes_begin_offset = 0;
        size_t logic_chart_all_notes_end_offset = 0;
        size_t logic_chart_timing_vecs_begin_offset = 0;
        size_t logic_chart_timing_vecs_end_offset = 0;
        size_t logic_chart_timing_grp_begin_offset = 0;
        size_t logic_chart_timing_grp_end_offset = 0;
        size_t timing_group_hidden_flag_offset = 0;
        size_t logic_chart_arc_groups_begin_offset = 0;
        size_t logic_chart_arc_groups_end_offset = 0;
        size_t logic_chart_max_note_ms_offset = 0;
        size_t logic_chart_audio_offset_offset = 0;
        size_t logic_chart_timing_density_offset = 0;
        size_t logic_chart_is_mirror_offset = 0;
        size_t logic_chart_custom_mirror_map_flag_offset = 0;
        size_t logic_chart_note_speed_offset = 0;
        size_t logic_chart_scroll_factor_offset = 0;
        size_t logic_chart_sky_input_flip_offset = 0;
        size_t logic_chart_preserve_extra_arc_color_offset = 0;

        size_t logic_timing_event_start_ms_offset = 0;
        size_t logic_timing_event_end_ms_offset = 0;
        size_t logic_timing_event_eff_bpm_offset = 0;
        size_t logic_timing_event_beats_offset = 0;
        size_t logic_timing_event_raw_bpm_offset = 0;
        size_t logic_timing_event_sec_per_beat_offset = 0;

        // LogicNote / LongNote / Arc / ArcTap / ArcGroup / Controls
        size_t logic_note_expected_slots = 0;
        size_t logic_long_note_expected_slots = 0;
        size_t logic_note_update_slot = 0;
        size_t logic_long_note_on_held_slot = 0;

        size_t logic_note_missed_flag_offset = 0;
        size_t logic_note_judged_flag_offset = 0;
        size_t logic_note_judge_result_offset = 0;
        size_t logic_note_timing_group_offset = 0;
        size_t logic_note_start_time_ms_offset = 0;
        size_t logic_note_end_time_ms_offset = 0;
        size_t logic_note_start_pos_offset = 0;
        size_t logic_note_end_pos_offset = 0;
        size_t logic_note_progress_z_offset = 0;
        size_t logic_note_render_note_offset = 0;
        size_t logic_note_timing_event_offset = 0;
        size_t logic_note_timing_group_idx_offset = 0;
        size_t logic_note_active_flag_offset = 0;
        size_t logic_note_group_hidden_offset = 0;
        size_t logic_note_id_offset = 0;

        size_t logic_long_note_held_flag0_offset = 0;
        size_t logic_long_note_held_flag1_offset = 0;
        size_t logic_long_note_ticked_flag_offset = 0;
        size_t logic_long_note_judge_pts_begin_offset = 0;
        size_t logic_long_note_judge_pts_end_offset = 0;
        size_t logic_long_note_judge_pt_stride = 0;
        size_t logic_long_note_judge_pt_time_offset = 0;
        size_t logic_long_note_judge_pt_judged_offset = 0;
        size_t logic_hold_touched_flag_offset = 0;

        size_t logic_arc_group_lock_flag0_offset = 0;
        size_t logic_arc_group_lock_flag1_offset = 0;
        size_t logic_arc_group_lock_flag2_offset = 0;
        size_t logic_arc_group_lock_expire_ms_offset = 0;
        size_t logic_arc_group_touched_frame_offset = 0;
        size_t logic_arc_group_holding_offset = 0;
        size_t logic_arc_group_highlight_timer_offset = 0;
        size_t logic_arc_group_last_touch_ms_offset = 0;

        size_t logic_camera_control_dur_ms_offset = 0;
        size_t logic_scene_control_type_offset = 0;
        size_t logic_scene_control_param1_offset = 0;
        size_t logic_scene_control_param2_offset = 0;

        size_t logic_arc_void_type_offset = 0;
        size_t logic_arc_color_state_offset = 0;
        size_t logic_arc_start_y_factor_offset = 0;
        size_t logic_arc_end_y_factor_offset = 0;
        size_t logic_arc_touch_point_offset = 0;
        size_t logic_arc_group_ptr_offset = 0;
        size_t logic_arc_arctaps_begin_offset = 0;
        size_t logic_arc_arctaps_end_offset = 0;
        size_t logic_arc_color_offset = 0;
        size_t logic_arctap_world_pos_offset = 0;
        size_t arc_color_state_red_timer_offset = 0;
        size_t arc_color_state_red_start_offset = 0;

        // NotePosition
        size_t note_pos_x_offset = 0;
        size_t note_pos_y_offset = 0;
        size_t note_pos_lane_offset = 0;
        size_t note_pos_touch_lane_offset = 0;
        size_t note_pos_sky_touch_offset = 0;

        // RenderNote
        size_t render_note_expected_slots = 0;
        size_t render_note_get_logic_note_slot = 0;
        size_t render_note_update_pos_slot = 0;
        size_t render_note_update_slot = 0;
        size_t render_arc_enable_clip_slot = 0;
        size_t render_note_judge_x_offset = 0;
        size_t render_note_judge_y_offset = 0;
        size_t render_note_logic_note_offset = 0;
        size_t render_arc_body_node_offset = 0;
        size_t render_arc_mesh_child_offset = 0;
        size_t render_arc_head_node_offset = 0;
        size_t render_arctap_model_offset = 0;
        size_t render_arc_cap_sprite_offset = 0;
        size_t render_arctap_ground_shadow_offset = 0;
        size_t render_arctap_maya_hidden_offset = 0;

        // GameTimeline & Clock
        size_t timeline_start_mono_ms_offset = 0;
        size_t timeline_override_ms_offset = 0;
        size_t timeline_paused_time_base_offset = 0;
        size_t timeline_audio_offset_ms_offset = 0;
        size_t timeline_use_override_offset = 0;
        size_t timeline_audio_started_offset = 0;
        size_t timeline_raw_audio_ms_offset = 0;
        size_t timeline_audio_start_chart_ms_offset = 0;
        size_t timeline_music_start_offset = 0;
        size_t clock_origin_offset = 0;
        size_t clock_current_offset = 0;
        size_t clock_reference_offset = 0;
        size_t clock_offset_field = 0;
        size_t clock_frozen_offset = 0;
        size_t clock_arrived_offset = 0;
        size_t clock_seek_offset = 0;

        // ScoreState
        size_t score_state_max_combo_offset = 0;
        size_t score_state_score_offset = 0;
        size_t score_state_score_shadow_offset = 0;
        size_t score_state_hp_offset = 0;
        size_t score_state_initial_hp_offset = 0;
        size_t score_state_combo_offset = 0;
        size_t score_state_max_pure_offset = 0;
        size_t score_state_pure_offset = 0;
        size_t score_state_far_offset = 0;
        size_t score_state_lost_offset = 0;
        size_t score_state_max_pure_shadow_offset = 0;
        size_t score_state_pure_shadow_offset = 0;
        size_t score_state_far_shadow_offset = 0;
        size_t score_state_far_late_offset = 0;
        size_t score_state_far_early_offset = 0;
        size_t score_state_pure_late_offset = 0;
        size_t score_state_pure_early_offset = 0;
        size_t score_state_final_score_ptr_offset = 0;
        size_t score_state_partner_combo_trig_offset = 0;
        size_t score_state_delta_sum_offset = 0;
        size_t score_state_timed_count_offset = 0;
        size_t score_state_lifebar_active_idx_offset = 0;
        size_t score_state_lifebar_vec_begin_offset = 0;
        size_t score_state_lifebar_vec_end_offset = 0;
        size_t lifebar_state_hp_offset = 0;
        size_t lifebar_state_initial_hp_offset = 0;

        // SpecialSceneModifier
        size_t special_scene_modifier_base_slots = 0;
        size_t special_scene_anomaly_tick_slot = 0;
        size_t special_scene_anomaly_trigger_slot = 0;
        size_t special_scene_audio_fade_slot = 0;
        size_t special_scene_finish_delay_slot = 0;

        // Chart Compilation AST & Global RVAs
        uintptr_t token_global_rva = 0;
        uintptr_t descriptor_lparen_rva = 0;
        uintptr_t descriptor_rparen_rva = 0;
        uintptr_t descriptor_comma_rva = 0;
        uintptr_t descriptor_semicolon_rva = 0;
        uintptr_t timing_event_vtable_rva = 0;
        size_t ast_notes_vec_offset = 0;
        size_t ast_timing_groups_vec_offset = 0;
    };

    struct SongSelectLayout {
        size_t expected_slots = 0;
        size_t on_diff_changed_slot = 0;
        size_t song_selected_slot = 0;
        size_t select_song_slot = 0;

        size_t selected_song_ptr_offset = 0;
        size_t selected_difficulty_offset = 0;
        size_t song_id_string_offset = 0;
        size_t game_manager_song_db_offset = 0;
    };

    struct LiveCatalogLayout {
        uintptr_t game_manager_singleton_rva = 0;
        size_t game_manager_catalogue_offset = 0;

        size_t temp_catalogue_size = 0;
        size_t songs_order_vector_offset = 0;
        size_t songs_by_id_tree_offset = 0;
        size_t songs_by_idx_tree_offset = 0;
        size_t packs_order_vector_offset = 0;
        size_t packs_by_id_tree_offset = 0;
        size_t favorites_by_id_tree_offset = 0;

        size_t pack_ordinal_offset = 0;
        size_t pack_id_offset = 0;
        size_t song_id_offset = 0;
        size_t song_idx_offset = 0;
        int32_t song_no_index_sentinel = -5005522;
        size_t song_bg_offset = 0;
        size_t song_bg_inverse_offset = 0;
        size_t song_pack_ptr_offset = 0;
        size_t song_diff_ptrs_offset = 0;
        size_t song_diff_present_offset = 0;
        size_t diff_unlock_ptr_offset = 0;
        size_t unlock_object_size = 0;
        size_t diff_bg_offset = 0;
        size_t diff_bg_inverse_offset = 0;
        size_t diff_rating_class_offset = 0;

        size_t song_list_state_handle_offset = 0;
        size_t song_list_selected_pack_offset = 0;
        size_t cell_rating_class_offset = 0;
        size_t cell_song_ptr_offset = 0;
        size_t cell_flag_locked_offset = 0;
        size_t favorite_closure_cell_offset = 0;
    };

    struct OnlineIsolationLayout {
        uintptr_t game_manager_singleton_rva = 0;
        size_t game_manager_score_manager_offset = 0;
        size_t score_manager_db_offset = 0;
        size_t score_manager_scores_vec_offset = 0;
        size_t score_manager_clears_vec_offset = 0;
        size_t score_manager_shadow_size = 0;
        size_t result_scene_holder_offset = 0;
        size_t result_holder_data_offset = 0;
        size_t result_data_song_id_offset = 0;
        size_t result_data_not_saved_offset = 0;
        std::array<uintptr_t, 9> result_upload_check_return_rvas{};
    };

    struct NativeMenuLayout {
        uintptr_t gameplay_title_return_rva = 0;
        uintptr_t gameplay_page_return_rva = 0;
        uintptr_t auto_cal_audio_idx_word_rva = 0;
        uint32_t auto_cal_audio_idx_orig_word = 0;
        uintptr_t perf_visual_idx_word_rva = 0;
        uint32_t perf_visual_idx_orig_word = 0;
        uintptr_t perf_visual_page_ptr_word_rva = 0;
        uint32_t perf_visual_page_ptr_orig_word = 0;

        size_t pause_overlay_interactive_offset = 0;
        size_t pause_overlay_root_offset = 0;
        size_t pause_overlay_resume_btn_offset = 0;
        size_t pause_overlay_retry_btn_offset = 0;
        size_t pause_overlay_quit_btn_offset = 0;
    };

    struct HttpClientLayout {
        size_t request_type_offset = 0;
        size_t request_url_offset = 0;
        size_t response_request_offset = 0;
        size_t response_succeed_offset = 0;
        size_t response_code_offset = 0;
    };

    struct StoryLayout {
        size_t story_scene_expected_slots = 0;
        size_t story_scene_open_entry_slot = 0;
        size_t story_entry_id_offset = 0;

        size_t vn_scene_expected_slots = 0;
        size_t vn_scene_init_with_script_slot = 0;
        size_t vn_scene_script_ptr_offset = 0;
        size_t vn_scene_entry_ptr_offset = 0;

        size_t vn_script_expected_slots = 0;
        size_t vn_script_load_slot = 0;

        size_t vn_command_expected_slots = 0;
        size_t vn_command_execute_slot = 0;
        size_t vn_say_text_offset = 0;
        size_t vn_play_game_song_id_offset = 0;
    };

    struct PartnerLayout {
        size_t background_char_expected_slots = 0;
        size_t background_char_set_char_slot = 0;
        size_t character_ability_expected_slots = 0;
        size_t ability_get_gauge_type_slot = 0;
        size_t ability_get_gauge_visual_slot = 0;
        size_t ability_get_extra_lost_damage_slot = 0;
        size_t ability_get_drain_interval_slot = 0;
    };

    struct CourseModeLayout {
        size_t course_select_expected_slots = 0;
        size_t course_select_init_slot = 0;
        size_t course_select_update_slot = 0;
        size_t course_card_expected_slots = 0;
        size_t course_card_init_slot = 0;
        size_t course_result_expected_slots = 0;
        size_t course_result_on_enter_slot = 0;
        size_t course_result_init_slot = 0;
        size_t parallel_event_expected_slots = 0;
        size_t parallel_result_expected_slots = 0;
    };

    std::string profile_id = "baseline";
    std::string profile_source = "compiled-fallback";
    bool verified_layout = false;

    AppDelegateLayout app_delegate{};
    FileUtilsLayout file_utils{};
    CocosNodeLayout cocos_node{};
    CocosWidgetLayout cocos_widget{};
    DirectorLayout director{};
    GLViewLayout gl_view{};
    DrawNodeLayout draw_node{};
    CameraLayout camera{};
    AudioLayout audio{};
    GameplayLayout gameplay{};
    SongSelectLayout song_select{};
    LiveCatalogLayout live_catalog{};
    OnlineIsolationLayout online_isolation{};
    NativeMenuLayout native_menu{};
    HttpClientLayout http_client{};
    StoryLayout story{};
    PartnerLayout partner{};
    CourseModeLayout course_mode{};

    [[nodiscard]] static const ResolvedBindings& baseline();
    [[nodiscard]] static std::shared_ptr<const ResolvedBindings> baseline_shared();
    [[nodiscard]] static std::shared_ptr<const ResolvedBindings> from_profile(
        const core::BindingProfile* profile,
        std::string_view image_build_id = {});
    [[nodiscard]] static std::shared_ptr<const ResolvedBindings> from_image(
        const core::IBinaryImage& image);
};

} // namespace ark::bindings
