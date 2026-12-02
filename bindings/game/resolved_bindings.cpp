#include "game/resolved_bindings.hpp"

#include <algorithm>
#include <string>

#include "ark/core/binding_profile.hpp"
#include "cocos312/node_abi.hpp"
#include "game/platform_bindings.hpp"
#include "game/targets.hpp"

namespace ark::bindings {

namespace {

size_t resolve_slot(const core::BindingProfile* profile, std::string_view key, size_t fallback) {
    return profile ? profile->vtable_slot(key, fallback) : fallback;
}

size_t resolve_off(const core::BindingProfile* profile, std::string_view key, size_t fallback) {
    return profile ? profile->struct_offset(key, fallback) : fallback;
}

uintptr_t resolve_rva(const core::BindingProfile* profile, std::string_view key, uintptr_t fallback) {
    return profile ? profile->data_rva(key, fallback) : fallback;
}

ResolvedBindings build_resolved(const core::BindingProfile* profile, std::string_view image_build_id) {
    ResolvedBindings b{};
    if (profile) {
        b.profile_id = profile->profile_id;
        b.profile_source = profile->source;
    }
    b.verified_layout = has_verified_game_profile(profile, image_build_id);

    auto slot = [&](std::string_view k, size_t fb) { return resolve_slot(profile, k, fb); };
    auto off = [&](std::string_view k, size_t fb) { return resolve_off(profile, k, fb); };
    auto rva = [&](std::string_view k, uintptr_t fb) { return resolve_rva(profile, k, fb); };

    // AppDelegateSlots
    b.app_delegate.did_finish_launching_slot =
        slot("AppDelegateSlots.ApplicationDidFinishLaunching", AppDelegateSlots::kApplicationDidFinishLaunching);
    b.app_delegate.did_enter_background_slot =
        slot("AppDelegateSlots.ApplicationDidEnterBackground", AppDelegateSlots::kApplicationDidEnterBackground);
    b.app_delegate.will_enter_foreground_slot =
        slot("AppDelegateSlots.ApplicationWillEnterForeground", AppDelegateSlots::kApplicationWillEnterForeground);
    b.app_delegate.init_gl_context_attrs_slot =
        slot("AppDelegateSlots.InitGLContextAttrs", AppDelegateSlots::kInitGLContextAttrs);
    b.app_delegate.expected_slot_count =
        slot("AppDelegateSlots.ExpectedSlotCount", AppDelegateSlots::kExpectedSlotCount);

    // FileUtilsSlots
    b.file_utils.purge_cached_entries_slot =
        slot("FileUtilsSlots.PurgeCachedEntries", FileUtilsSlots::kPurgeCachedEntries);
    b.file_utils.get_string_from_file_slot =
        slot("FileUtilsSlots.GetStringFromFile", FileUtilsSlots::kGetStringFromFile);
    b.file_utils.get_data_from_file_slot =
        slot("FileUtilsSlots.GetDataFromFile", FileUtilsSlots::kGetDataFromFile);
    b.file_utils.get_contents_slot =
        slot("FileUtilsSlots.GetContents", FileUtilsSlots::kGetContents);
    b.file_utils.get_file_data_slot =
        slot("FileUtilsSlots.GetFileData", FileUtilsSlots::kGetFileData);
    b.file_utils.full_path_for_filename_slot =
        slot("FileUtilsSlots.FullPathForFilename", FileUtilsSlots::kFullPathForFilename);
    b.file_utils.get_writable_path_slot =
        slot("FileUtilsSlots.GetWritablePath", FileUtilsSlots::kGetWritablePath);
    b.file_utils.is_absolute_path_slot =
        slot("FileUtilsSlots.IsAbsolutePath", FileUtilsSlots::kIsAbsolutePath);
    b.file_utils.init_slot =
        slot("FileUtilsSlots.Init", FileUtilsSlots::kInit);
    b.file_utils.is_file_exist_internal_slot =
        slot("FileUtilsSlots.IsFileExistInternal", FileUtilsSlots::kIsFileExistInternal);
    b.file_utils.is_directory_exist_internal_slot =
        slot("FileUtilsSlots.IsDirectoryExistInternal", FileUtilsSlots::kIsDirectoryExistInternal);
    b.file_utils.expected_slot_count =
        slot("FileUtilsSlots.ExpectedSlotCount", FileUtilsSlots::kExpectedSlotCount);

    // CocosNodeOffsets + CocosNodeSlots + GraphicsMediaSignatures::kNodeSetGLProgramSlot
    b.cocos_node.ref_count_offset = off("CocosNodeOffsets.RefCount", CocosNodeOffsets::kRefCount);
    b.cocos_node.rotation_3d_offset = off("CocosNodeOffsets.Rotation3D", CocosNodeOffsets::kRotation3D);
    b.cocos_node.scale_x_offset = off("CocosNodeOffsets.ScaleX", CocosNodeOffsets::kScaleX);
    b.cocos_node.scale_y_offset = off("CocosNodeOffsets.ScaleY", CocosNodeOffsets::kScaleY);
    b.cocos_node.scale_z_offset = off("CocosNodeOffsets.ScaleZ", CocosNodeOffsets::kScaleZ);
    b.cocos_node.position_offset = off("CocosNodeOffsets.Position", CocosNodeOffsets::kPosition);
    b.cocos_node.position_z_offset = off("CocosNodeOffsets.PositionZ", CocosNodeOffsets::kPositionZ);
    b.cocos_node.skew_x_offset = off("CocosNodeOffsets.SkewX", CocosNodeOffsets::kSkewX);
    b.cocos_node.skew_y_offset = off("CocosNodeOffsets.SkewY", CocosNodeOffsets::kSkewY);
    b.cocos_node.anchor_in_points_offset = off("CocosNodeOffsets.AnchorInPoints", CocosNodeOffsets::kAnchorInPoints);
    b.cocos_node.anchor_point_offset = off("CocosNodeOffsets.AnchorPoint", CocosNodeOffsets::kAnchorPoint);
    b.cocos_node.content_size_offset = off("CocosNodeOffsets.ContentSize", CocosNodeOffsets::kContentSize);
    b.cocos_node.children_ptr_offset = off("CocosNodeOffsets.ChildrenPtr", CocosNodeOffsets::kChildrenPtr);
    b.cocos_node.parent_offset = off("CocosNodeOffsets.Parent", CocosNodeOffsets::kParent);
    b.cocos_node.tag_offset = off("CocosNodeOffsets.Tag", CocosNodeOffsets::kTag);
    b.cocos_node.name_offset = off("CocosNodeOffsets.Name", CocosNodeOffsets::kName);
    b.cocos_node.gl_program_state_offset = off("CocosNodeOffsets.GLProgramState", CocosNodeOffsets::kGLProgramState);
    b.cocos_node.visible_offset = off("CocosNodeOffsets.Visible", CocosNodeOffsets::kVisible);
    b.cocos_node.ignore_anchor_point_offset =
        off("CocosNodeOffsets.IgnoreAnchorPoint", CocosNodeOffsets::kIgnoreAnchorPoint);
    b.cocos_node.displayed_opacity_offset =
        off("CocosNodeOffsets.DisplayedOpacity", CocosNodeOffsets::kDisplayedOpacity);
    b.cocos_node.real_opacity_offset = off("CocosNodeOffsets.RealOpacity", CocosNodeOffsets::kRealOpacity);
    b.cocos_node.displayed_color_offset = off("CocosNodeOffsets.DisplayedColor", CocosNodeOffsets::kDisplayedColor);
    b.cocos_node.real_color_offset = off("CocosNodeOffsets.RealColor", CocosNodeOffsets::kRealColor);
    b.cocos_node.cascade_color_offset = off("CocosNodeOffsets.CascadeColor", CocosNodeOffsets::kCascadeColor);
    b.cocos_node.cascade_opacity_offset = off("CocosNodeOffsets.CascadeOpacity", CocosNodeOffsets::kCascadeOpacity);
    b.cocos_node.camera_mask_offset = off("CocosNodeOffsets.CameraMask", CocosNodeOffsets::kCameraMask);

    b.cocos_node.expected_slot_count = slot("CocosNodeSlots.ExpectedSlotCount", CocosNodeSlots::kExpectedSlotCount);
    b.cocos_node.set_local_z_order_slot = slot("CocosNodeSlots.SetLocalZOrder", CocosNodeSlots::kSetLocalZOrder);
    b.cocos_node.get_local_z_order_slot = slot("CocosNodeSlots.GetLocalZOrder", CocosNodeSlots::kGetLocalZOrder);
    b.cocos_node.set_global_z_order_slot = slot("CocosNodeSlots.SetGlobalZOrder", CocosNodeSlots::kSetGlobalZOrder);
    b.cocos_node.set_scale_x_slot = slot("CocosNodeSlots.SetScaleX", CocosNodeSlots::kSetScaleX);
    b.cocos_node.get_scale_x_slot = slot("CocosNodeSlots.GetScaleX", CocosNodeSlots::kGetScaleX);
    b.cocos_node.set_scale_y_slot = slot("CocosNodeSlots.SetScaleY", CocosNodeSlots::kSetScaleY);
    b.cocos_node.get_scale_y_slot = slot("CocosNodeSlots.GetScaleY", CocosNodeSlots::kGetScaleY);
    b.cocos_node.set_scale_z_slot = slot("CocosNodeSlots.SetScaleZ", CocosNodeSlots::kSetScaleZ);
    b.cocos_node.get_scale_z_slot = slot("CocosNodeSlots.GetScaleZ", CocosNodeSlots::kGetScaleZ);
    b.cocos_node.set_scale_slot = slot("CocosNodeSlots.SetScale", CocosNodeSlots::kSetScale);
    b.cocos_node.set_scale_xy_slot = slot("CocosNodeSlots.SetScaleXY", CocosNodeSlots::kSetScaleXY);
    b.cocos_node.set_position_slot = slot("CocosNodeSlots.SetPosition", CocosNodeSlots::kSetPosition);
    b.cocos_node.set_position_x_slot = slot("CocosNodeSlots.SetPositionX", CocosNodeSlots::kSetPositionX);
    b.cocos_node.get_position_x_slot = slot("CocosNodeSlots.GetPositionX", CocosNodeSlots::kGetPositionX);
    b.cocos_node.set_position_y_slot = slot("CocosNodeSlots.SetPositionY", CocosNodeSlots::kSetPositionY);
    b.cocos_node.get_position_y_slot = slot("CocosNodeSlots.GetPositionY", CocosNodeSlots::kGetPositionY);
    b.cocos_node.set_position_3d_slot = slot("CocosNodeSlots.SetPosition3D", CocosNodeSlots::kSetPosition3D);
    b.cocos_node.set_skew_x_slot = slot("CocosNodeSlots.SetSkewX", CocosNodeSlots::kSetSkewX);
    b.cocos_node.get_skew_x_slot = slot("CocosNodeSlots.GetSkewX", CocosNodeSlots::kGetSkewX);
    b.cocos_node.set_skew_y_slot = slot("CocosNodeSlots.SetSkewY", CocosNodeSlots::kSetSkewY);
    b.cocos_node.get_skew_y_slot = slot("CocosNodeSlots.GetSkewY", CocosNodeSlots::kGetSkewY);
    b.cocos_node.set_anchor_point_slot = slot("CocosNodeSlots.SetAnchorPoint", CocosNodeSlots::kSetAnchorPoint);
    b.cocos_node.set_content_size_slot = slot("CocosNodeSlots.SetContentSize", CocosNodeSlots::kSetContentSize);
    b.cocos_node.set_visible_slot = slot("CocosNodeSlots.SetVisible", CocosNodeSlots::kSetVisible);
    b.cocos_node.is_visible_slot = slot("CocosNodeSlots.IsVisible", CocosNodeSlots::kIsVisible);
    b.cocos_node.set_rotation_slot = slot("CocosNodeSlots.SetRotation", CocosNodeSlots::kSetRotation);
    b.cocos_node.get_rotation_slot = slot("CocosNodeSlots.GetRotation", CocosNodeSlots::kGetRotation);
    b.cocos_node.set_rotation_3d_slot = slot("CocosNodeSlots.SetRotation3D", CocosNodeSlots::kSetRotation3D);
    b.cocos_node.get_rotation_3d_slot = slot("CocosNodeSlots.GetRotation3D", CocosNodeSlots::kGetRotation3D);
    b.cocos_node.set_ignore_anchor_slot = slot("CocosNodeSlots.SetIgnoreAnchor", CocosNodeSlots::kSetIgnoreAnchor);
    b.cocos_node.is_ignore_anchor_slot = slot("CocosNodeSlots.IsIgnoreAnchor", CocosNodeSlots::kIsIgnoreAnchor);
    b.cocos_node.add_child_slot = slot("CocosNodeSlots.AddChild", CocosNodeSlots::kAddChild);
    b.cocos_node.add_child_z_order_slot = slot("CocosNodeSlots.AddChildZOrder", CocosNodeSlots::kAddChildZOrder);
    b.cocos_node.get_child_by_tag_slot = slot("CocosNodeSlots.GetChildByTag", CocosNodeSlots::kGetChildByTag);
    b.cocos_node.get_child_by_name_slot = slot("CocosNodeSlots.GetChildByName", CocosNodeSlots::kGetChildByName);
    b.cocos_node.get_children_slot = slot("CocosNodeSlots.GetChildren", CocosNodeSlots::kGetChildren);
    b.cocos_node.get_children_count_slot = slot("CocosNodeSlots.GetChildrenCount", CocosNodeSlots::kGetChildrenCount);
    b.cocos_node.get_parent_slot = slot("CocosNodeSlots.GetParent", CocosNodeSlots::kGetParent);
    b.cocos_node.remove_from_parent_slot = slot("CocosNodeSlots.RemoveFromParent", CocosNodeSlots::kRemoveFromParent);
    b.cocos_node.remove_with_cleanup_slot =
        slot("CocosNodeSlots.RemoveWithCleanup", CocosNodeSlots::kRemoveWithCleanup);
    b.cocos_node.remove_child_slot = slot("CocosNodeSlots.RemoveChild", CocosNodeSlots::kRemoveChild);
    b.cocos_node.remove_all_children_slot =
        slot("CocosNodeSlots.RemoveAllChildren", CocosNodeSlots::kRemoveAllChildren);
    b.cocos_node.remove_all_cleanup_slot = slot("CocosNodeSlots.RemoveAllCleanup", CocosNodeSlots::kRemoveAllCleanup);
    b.cocos_node.get_tag_slot = slot("CocosNodeSlots.GetTag", CocosNodeSlots::kGetTag);
    b.cocos_node.set_tag_slot = slot("CocosNodeSlots.SetTag", CocosNodeSlots::kSetTag);
    b.cocos_node.get_name_slot = slot("CocosNodeSlots.GetName", CocosNodeSlots::kGetName);
    b.cocos_node.set_name_slot = slot("CocosNodeSlots.SetName", CocosNodeSlots::kSetName);
    b.cocos_node.set_gl_program_slot =
        slot("GraphicsMediaSignatures.NodeSetGLProgramSlot", GraphicsMediaSignatures::kNodeSetGLProgramSlot);
    b.cocos_node.on_enter_slot = slot("CocosNodeSlots.OnEnter", CocosNodeSlots::kOnEnter);
    b.cocos_node.on_enter_trans_finish_slot =
        slot("CocosNodeSlots.OnEnterTransFinish", CocosNodeSlots::kOnEnterTransFinish);
    b.cocos_node.on_exit_slot = slot("CocosNodeSlots.OnExit", CocosNodeSlots::kOnExit);
    b.cocos_node.on_exit_trans_start_slot =
        slot("CocosNodeSlots.OnExitTransStart", CocosNodeSlots::kOnExitTransStart);
    b.cocos_node.cleanup_slot = slot("CocosNodeSlots.Cleanup", CocosNodeSlots::kCleanup);
    b.cocos_node.visit_slot = slot("CocosNodeSlots.Visit", CocosNodeSlots::kVisit);
    b.cocos_node.update_slot = slot("CocosNodeSlots.Update", CocosNodeSlots::kUpdate);
    b.cocos_node.set_node_to_parent_transform_slot =
        slot("CocosNodeSlots.SetNodeToParentTransform", CocosNodeSlots::kSetNodeToParentTransform);
    b.cocos_node.get_node_to_world_transform_slot =
        slot("CocosNodeSlots.GetNodeToWorldTransform", CocosNodeSlots::kGetNodeToWorldTransform);
    b.cocos_node.get_opacity_slot = slot("CocosNodeSlots.GetOpacity", CocosNodeSlots::kGetOpacity);
    b.cocos_node.get_displayed_opacity_slot =
        slot("CocosNodeSlots.GetDisplayedOpacity", CocosNodeSlots::kGetDisplayedOpacity);
    b.cocos_node.set_opacity_slot = slot("CocosNodeSlots.SetOpacity", CocosNodeSlots::kSetOpacity);
    b.cocos_node.is_cascade_opacity_slot = slot("CocosNodeSlots.IsCascadeOpacity", CocosNodeSlots::kIsCascadeOpacity);
    b.cocos_node.set_cascade_opacity_slot =
        slot("CocosNodeSlots.SetCascadeOpacity", CocosNodeSlots::kSetCascadeOpacity);
    b.cocos_node.get_color_slot = slot("CocosNodeSlots.GetColor", CocosNodeSlots::kGetColor);
    b.cocos_node.get_displayed_color_slot =
        slot("CocosNodeSlots.GetDisplayedColor", CocosNodeSlots::kGetDisplayedColor);
    b.cocos_node.set_color_slot = slot("CocosNodeSlots.SetColor", CocosNodeSlots::kSetColor);
    b.cocos_node.is_cascade_color_slot = slot("CocosNodeSlots.IsCascadeColor", CocosNodeSlots::kIsCascadeColor);
    b.cocos_node.set_cascade_color_slot = slot("CocosNodeSlots.SetCascadeColor", CocosNodeSlots::kSetCascadeColor);
    b.cocos_node.set_camera_mask_slot = slot("CocosNodeSlots.SetCameraMask", CocosNodeSlots::kSetCameraMask);
    b.cocos_node.init_slot = slot("CocosNodeSlots.Init", CocosNodeSlots::kInit);

    // CocosWidgetSlots + CocosLayoutSlots
    b.cocos_widget.set_enabled_slot = slot("CocosWidgetSlots.SetEnabled", CocosWidgetSlots::kSetEnabled);
    b.cocos_widget.set_touch_enabled_slot = slot("CocosWidgetSlots.SetTouchEnabled", CocosWidgetSlots::kSetTouchEnabled);
    b.cocos_widget.is_touch_enabled_slot = slot("CocosWidgetSlots.IsTouchEnabled", CocosWidgetSlots::kIsTouchEnabled);
    b.cocos_widget.set_swallow_touches_slot =
        slot("CocosWidgetSlots.SetSwallowTouches", CocosWidgetSlots::kSetSwallowTouches);
    b.cocos_widget.is_swallow_touches_slot =
        slot("CocosWidgetSlots.IsSwallowTouches", CocosWidgetSlots::kIsSwallowTouches);
    b.cocos_widget.create_clone_instance_slot =
        slot("CocosWidgetSlots.CreateCloneInstance", CocosWidgetSlots::kCreateCloneInstance);
    b.cocos_widget.copy_special_properties_slot =
        slot("CocosWidgetSlots.CopySpecialProperties", CocosWidgetSlots::kCopySpecialProperties);
    b.cocos_widget.enabled_offset = off("CocosWidgetSlots.EnabledOffset", CocosWidgetSlots::kEnabledOffset);
    b.cocos_widget.ignore_content_adapt_offset =
        off("CocosWidgetSlots.IgnoreContentAdaptOffset", CocosWidgetSlots::kIgnoreContentAdaptOffset);
    b.cocos_widget.custom_size_width_offset =
        off("CocosWidgetSlots.CustomSizeWidthOffset", CocosWidgetSlots::kCustomSizeWidthOffset);
    b.cocos_widget.custom_size_height_offset =
        off("CocosWidgetSlots.CustomSizeHeightOffset", CocosWidgetSlots::kCustomSizeHeightOffset);
    b.cocos_widget.touch_enabled_offset =
        off("CocosWidgetSlots.TouchEnabledOffset", CocosWidgetSlots::kTouchEnabledOffset);
    b.cocos_widget.swallow_touches_offset =
        off("CocosWidgetSlots.SwallowTouchesOffset", CocosWidgetSlots::kSwallowTouchesOffset);
    b.cocos_widget.text_font_name_offset =
        off("CocosWidgetSlots.TextFontNameOffset", CocosWidgetSlots::kTextFontNameOffset);
    b.cocos_widget.text_font_size_offset =
        off("CocosWidgetSlots.TextFontSizeOffset", CocosWidgetSlots::kTextFontSizeOffset);
    b.cocos_widget.text_label_renderer_offset =
        off("CocosWidgetSlots.TextLabelRendererOffset", CocosWidgetSlots::kTextLabelRendererOffset);
    b.cocos_widget.text_type_offset =
        off("CocosWidgetSlots.TextTypeOffset", CocosWidgetSlots::kTextTypeOffset);
    b.cocos_widget.button_title_renderer_offset =
        off("CocosWidgetSlots.ButtonTitleRendererOffset", CocosWidgetSlots::kButtonTitleRendererOffset);
    b.cocos_widget.label_current_type_offset =
        off("CocosWidgetSlots.LabelCurrentTypeOffset", CocosWidgetSlots::kLabelCurrentTypeOffset);
    b.cocos_widget.label_set_system_font_size_slot =
        slot("CocosWidgetSlots.LabelSetSystemFontSizeSlot", CocosWidgetSlots::kLabelSetSystemFontSizeSlot);
    b.cocos_widget.label_request_system_font_refresh_slot =
        slot("CocosWidgetSlots.LabelRequestSystemFontRefreshSlot",
             CocosWidgetSlots::kLabelRequestSystemFontRefreshSlot);

    b.cocos_widget.set_clipping_enabled_slot =
        slot("CocosLayoutSlots.SetClippingEnabled", CocosLayoutSlots::kSetClippingEnabled);
    b.cocos_widget.is_clipping_enabled_slot =
        slot("CocosLayoutSlots.IsClippingEnabled", CocosLayoutSlots::kIsClippingEnabled);
    b.cocos_widget.set_layout_type_slot = slot("CocosLayoutSlots.SetLayoutType", CocosLayoutSlots::kSetLayoutType);
    b.cocos_widget.get_layout_type_slot = slot("CocosLayoutSlots.GetLayoutType", CocosLayoutSlots::kGetLayoutType);
    b.cocos_widget.force_do_layout_slot = slot("CocosLayoutSlots.ForceDoLayout", CocosLayoutSlots::kForceDoLayout);

    // DirectorOffsets + DirectorSlots + CustomSceneFactorySignatures
    b.director.open_gl_view_offset = off("DirectorOffsets.OpenGLView", DirectorOffsets::kOpenGLView);
    b.director.running_scene_offset = off("DirectorOffsets.RunningScene", DirectorOffsets::kRunningScene);
    b.director.next_scene_offset = off("DirectorOffsets.NextScene", DirectorOffsets::kNextScene);
    b.director.send_cleanup_to_scene_offset =
        off("DirectorOffsets.SendCleanupToScene", DirectorOffsets::kSendCleanupToScene);
    b.director.scenes_stack_begin_offset = off("DirectorOffsets.ScenesStackBegin", DirectorOffsets::kScenesStackBegin);
    b.director.scenes_stack_end_offset = off("DirectorOffsets.ScenesStackEnd", DirectorOffsets::kScenesStackEnd);
    b.director.expected_slot_count = slot("DirectorSlots.ExpectedSlotCount", DirectorSlots::kExpectedSlotCount);
    b.director.main_loop_slot = slot("DirectorSlots.MainLoop", DirectorSlots::kMainLoop);
    b.director.scene_alloc_size =
        off("CustomSceneFactorySignatures.SceneAllocSize", CustomSceneFactorySignatures::kSceneAllocSize);
    b.director.start_scene_alloc_size =
        off("CustomSceneFactorySignatures.StartSceneAllocSize", CustomSceneFactorySignatures::kStartSceneAllocSize);
    b.director.scene_init_slot =
        slot("CustomSceneFactorySignatures.SceneInitSlot", CustomSceneFactorySignatures::kSceneInitSlot);

    // GLViewImplSlots + GLViewOffsets
    b.gl_view.expected_slot_count = slot("GLViewImplSlots.ExpectedSlotCount", GLViewImplSlots::kExpectedSlotCount);
    b.gl_view.get_design_resolution_size_slot =
        slot("GLViewImplSlots.GetDesignResolutionSize", GLViewImplSlots::kGetDesignResolutionSize);
    b.gl_view.handle_touches_begin_slot =
        slot("GLViewImplSlots.HandleTouchesBegin", GLViewImplSlots::kHandleTouchesBegin);
    b.gl_view.handle_touches_move_slot =
        slot("GLViewImplSlots.HandleTouchesMove", GLViewImplSlots::kHandleTouchesMove);
    b.gl_view.handle_touches_end_slot = slot("GLViewImplSlots.HandleTouchesEnd", GLViewImplSlots::kHandleTouchesEnd);
    if (b.verified_layout && profile) {
        b.gl_view.handle_touches_cancel_slot = slot("GLViewImplSlots.HandleTouchesCancel", 0);
    }

    b.gl_view.surface_width_offset = off("GLViewOffsets.SurfaceWidth", GLViewOffsets::kSurfaceWidth);
    b.gl_view.surface_height_offset = off("GLViewOffsets.SurfaceHeight", GLViewOffsets::kSurfaceHeight);
    b.gl_view.design_width_offset = off("GLViewOffsets.DesignWidth", GLViewOffsets::kDesignWidth);
    b.gl_view.design_height_offset = off("GLViewOffsets.DesignHeight", GLViewOffsets::kDesignHeight);
    b.gl_view.viewport_x_offset = off("GLViewOffsets.ViewportX", GLViewOffsets::kViewportX);
    b.gl_view.viewport_y_offset = off("GLViewOffsets.ViewportY", GLViewOffsets::kViewportY);
    b.gl_view.viewport_width_offset = off("GLViewOffsets.ViewportWidth", GLViewOffsets::kViewportWidth);
    b.gl_view.viewport_height_offset = off("GLViewOffsets.ViewportHeight", GLViewOffsets::kViewportHeight);
    b.gl_view.scale_x_offset = off("GLViewOffsets.ScaleX", GLViewOffsets::kScaleX);
    b.gl_view.scale_y_offset = off("GLViewOffsets.ScaleY", GLViewOffsets::kScaleY);
    b.gl_view.resolution_policy_offset = off("GLViewOffsets.ResolutionPolicy", GLViewOffsets::kResolutionPolicy);

    // CocosDrawNodeOffsets
    b.draw_node.buffer_capacity_offset = off("CocosDrawNodeOffsets.BufferCapacity", CocosDrawNodeOffsets::kBufferCapacity);
    b.draw_node.buffer_count_offset = off("CocosDrawNodeOffsets.BufferCount", CocosDrawNodeOffsets::kBufferCount);
    b.draw_node.buffer_ptr_offset = off("CocosDrawNodeOffsets.BufferPtr", CocosDrawNodeOffsets::kBufferPtr);
    b.draw_node.dirty_offset = off("CocosDrawNodeOffsets.Dirty", CocosDrawNodeOffsets::kDirty);

    // CocosCameraOffsets
    b.camera.camera_controller_camera_ptr_offset =
        off("CocosCameraOffsets.CameraControllerCameraPtr", CocosCameraOffsets::kCameraControllerCameraPtr);
    b.camera.projection_mat4_offset = off("CocosCameraOffsets.ProjectionMat4", CocosCameraOffsets::kProjectionMat4);
    b.camera.view_mat4_offset = off("CocosCameraOffsets.ViewMat4", CocosCameraOffsets::kViewMat4);
    b.camera.view_projection_mat4_offset =
        off("CocosCameraOffsets.ViewProjectionMat4", CocosCameraOffsets::kViewProjectionMat4);
    b.camera.view_projection_dirty_offset =
        off("CocosCameraOffsets.ViewProjectionDirty", CocosCameraOffsets::kViewProjectionDirty);
    b.camera.camera_flag_offset = off("CocosCameraOffsets.CameraFlag", CocosCameraOffsets::kCameraFlag);

    // AudioManagerOffsets + FmodProviderBgmAbi
    b.audio.game_manager_global_rva =
        rva("AudioManagerOffsets.GameManagerGlobalRva", AudioManagerOffsets::kGameManagerGlobalRva);
    b.audio.audio_manager_field_offset =
        off("AudioManagerOffsets.AudioManagerFieldOffset", AudioManagerOffsets::kAudioManagerFieldOffset);
    b.audio.audio_provider_field_offset =
        off("AudioManagerOffsets.AudioProviderFieldOffset", AudioManagerOffsets::kAudioProviderFieldOffset);
    b.audio.audio_provider_channel_group_offset =
        off("AudioManagerOffsets.AudioProviderChannelGroupOff", AudioManagerOffsets::kAudioProviderChannelGroupOff);
    b.audio.default_click_sfx_id = AudioManagerOffsets::kDefaultClickSfxId;
    b.audio.fmod_channel_vector_offset = off("FmodProviderBgmAbi.ChannelVector", FmodProviderBgmAbi::kChannelVector);
    b.audio.fmod_channel_record_size =
        off("FmodProviderBgmAbi.ChannelRecordSize", FmodProviderBgmAbi::kChannelRecordSize);
    b.audio.fmod_channel_in_record_offset =
        off("FmodProviderBgmAbi.ChannelInRecord", FmodProviderBgmAbi::kChannelInRecord);
    b.audio.fmod_get_position_code_offset =
        off("FmodProviderBgmAbi.GetPositionCodeOff", FmodProviderBgmAbi::kGetPositionCodeOff);
    if (b.verified_layout && profile) {
        b.audio.fmod_scheduled_voice_vector_offset = off("FmodProviderBgmAbi.ScheduledVoiceVector", 0);
        b.audio.fmod_scheduled_voice_record_size = off("FmodProviderBgmAbi.ScheduledVoiceRecordSize", 0);
        b.audio.fmod_scheduled_voice_sound_offset = off("FmodProviderBgmAbi.ScheduledVoiceSound", 0);
        b.audio.fmod_scheduled_voice_channel_offset = off("FmodProviderBgmAbi.ScheduledVoiceChannel", 0);
    }
    std::copy_n(FmodProviderBgmAbi::kGetPositionCode, b.audio.fmod_get_position_code.size(),
                b.audio.fmod_get_position_code.begin());

    // GameplaySeams + GameplayTimelineOffsets + ChartCompilationSignatures + AdvancedInputSignatures + GraphicsMediaSignatures
    auto& g = b.gameplay;
    g.game_scene_expected_slots = slot("GameplaySeams.GameSceneExpectedSlots", GameplaySeams::kGameSceneExpectedSlots);
    g.game_scene_on_enter_slot = slot("GameplaySeams.GameSceneOnEnterSlot", GameplaySeams::kGameSceneOnEnterSlot);
    g.game_scene_on_exit_slot = slot("GameplaySeams.GameSceneOnExitSlot", GameplaySeams::kGameSceneOnExitSlot);
    g.game_scene_visit_slot = slot("GameplaySeams.GameSceneVisitSlot", GameplaySeams::kGameSceneVisitSlot);
    g.game_scene_update_slot = slot("GameplaySeams.GameSceneUpdateSlot", GameplaySeams::kGameSceneUpdateSlot);
    g.game_scene_init_slot = slot("GameplaySeams.GameSceneInitSlot", GameplaySeams::kGameSceneInitSlot);
    g.game_scene_set_paused_slot = slot("GameplaySeams.GameSceneSetPausedSlot", GameplaySeams::kGameSceneSetPausedSlot);
    g.game_scene_special_mod_slot =
        slot("GameplaySeams.GameSceneSpecialModSlot", GameplaySeams::kGameSceneSpecialModSlot);
    g.game_scene_is_finished_slot =
        slot("GameplaySeams.GameSceneIsFinishedSlot", GameplaySeams::kGameSceneIsFinishedSlot);
    g.game_scene_quit_requested_slot =
        slot("GameplaySeams.GameSceneQuitRequestedSlot", GameplaySeams::kGameSceneQuitRequestedSlot);
    g.game_scene_note_event_slot = slot("GameplaySeams.GameSceneNoteEventSlot", GameplaySeams::kGameSceneNoteEventSlot);
    g.game_scene_note_judged_slot =
        slot("GameplaySeams.GameSceneNoteJudgedSlot", GameplaySeams::kGameSceneNoteJudgedSlot);
    g.game_scene_finish_slot = slot("GameplaySeams.GameSceneFinishSlot", GameplaySeams::kGameSceneFinishSlot);
    g.game_model_delegate_offset = static_cast<ptrdiff_t>(
        off("GameplaySeams.GameModelDelegateOffset", static_cast<size_t>(GameplaySeams::kGameModelDelegateOffset)));
    g.model_delegate_note_missed_slot =
        slot("GameplaySeams.ModelDelegateNoteMissedSlot", GameplaySeams::kModelDelegateNoteMissedSlot);
    g.model_delegate_note_judged_slot =
        slot("GameplaySeams.ModelDelegateNoteJudgedSlot", GameplaySeams::kModelDelegateNoteJudgedSlot);

    g.pause_layer_expected_slots =
        slot("GameplaySeams.PauseLayerExpectedSlots", GameplaySeams::kPauseLayerExpectedSlots);
    g.pause_layer_create_overlay_slot =
        slot("GameplaySeams.PauseLayerCreateOverlaySlot", GameplaySeams::kPauseLayerCreateOverlaySlot);
    g.pause_layer_overlay_root_offset =
        off("GameplaySeams.PauseLayerOverlayRootOffset", GameplaySeams::kPauseLayerOverlayRootOffset);
    g.main_menu_customize_button_offset =
        off("GameplaySeams.MainMenuCustomizeButtonOffset", GameplaySeams::kMainMenuCustomizeButtonOffset);

    g.game_scene_visual_handler_offset =
        off("GameplaySeams.GameSceneVisualHandlerOffset", GameplaySeams::kGameSceneVisualHandlerOffset);
    g.game_scene_special_modifier_offset =
        off("GameplaySeams.GameSceneSpecialModifierOffset", GameplaySeams::kGameSceneSpecialModifierOffset);
    g.game_scene_game_mode_offset =
        off("GameplaySeams.GameSceneGameModeOffset", GameplaySeams::kGameSceneGameModeOffset);
    g.game_scene_song_ptr_offset = off("GameplaySeams.GameSceneSongPtrOffset", GameplaySeams::kGameSceneSongPtrOffset);
    g.game_scene_difficulty_offset =
        off("GameplaySeams.GameSceneDifficultyOffset", GameplaySeams::kGameSceneDifficultyOffset);
    g.game_scene_gauge_type_offset =
        off("GameplaySeams.GameSceneGaugeTypeOffset", GameplaySeams::kGameSceneGaugeTypeOffset);
    g.game_scene_character_ability_offset =
        off("GameplaySeams.GameSceneCharacterAbilityOffset", GameplaySeams::kGameSceneCharacterAbilityOffset);
    g.game_scene_flag_344_offset = off("GameplaySeams.GameSceneFlag344Offset", GameplaySeams::kGameSceneFlag344Offset);
    g.game_scene_flag_348_offset = off("GameplaySeams.GameSceneFlag348Offset", GameplaySeams::kGameSceneFlag348Offset);
    g.game_scene_initial_hp_offset =
        off("GameplaySeams.GameSceneInitialHpOffset", GameplaySeams::kGameSceneInitialHpOffset);
    g.game_scene_replay_cursor_obj_offset =
        off("GameplaySeams.GameSceneReplayCursorObjOffset", GameplaySeams::kGameSceneReplayCursorObjOffset);
    g.game_scene_track_layer_offset =
        off("GameplaySeams.GameSceneTrackLayerOffset", GameplaySeams::kGameSceneTrackLayerOffset);
    g.game_scene_background_layer_offset =
        off("GameplaySeams.GameSceneBackgroundLayerOffset", GameplaySeams::kGameSceneBackgroundLayerOffset);
    g.game_scene_ui_layer_offset = off("GameplaySeams.GameSceneUILayerOffset", GameplaySeams::kGameSceneUILayerOffset);
    g.game_scene_screen_fx_host_offset =
        off("GraphicsMediaSignatures.GameSceneScreenFxHostOffset", GraphicsMediaSignatures::kGameSceneScreenFxHostOffset);
    g.game_scene_game_model_offset =
        off("GameplaySeams.GameSceneGameModelOffset", GameplaySeams::kGameSceneGameModelOffset);
    g.game_scene_logic_chart_offset =
        off("GameplaySeams.GameSceneLogicChartOffset", GameplaySeams::kGameSceneLogicChartOffset);
    g.game_scene_is_finished_offset =
        off("GameplaySeams.GameSceneIsFinishedOffset", GameplaySeams::kGameSceneIsFinishedOffset);
    if (b.verified_layout) g.game_scene_no_fail_offset = off("GameplaySeams.GameSceneNoFailOffset", 0);
    if (b.verified_layout) {
        g.arc_segment_start_position_offset = off("GameplaySeams.ArcSegmentStartPositionOffset", 0);
    }
    g.game_scene_is_paused_offset =
        off("GameplaySeams.GameSceneIsPausedOffset", GameplaySeams::kGameSceneIsPausedOffset);
    g.game_scene_mid_start_ms_offset =
        off("GameplayTimelineOffsets.GameSceneMidStartMsOffset", GameplayTimelineOffsets::kGameSceneMidStartMsOffset);
    g.game_scene_flag_4b8_offset = off("GameplaySeams.GameSceneFlag4B8Offset", GameplaySeams::kGameSceneFlag4B8Offset);
    g.game_scene_override_speed_int_offset =
        off("GameplaySeams.GameSceneOverrideSpeedIntOffset", GameplaySeams::kGameSceneOverrideSpeedIntOffset);
    g.game_scene_size_bytes = off("GameplaySeams.GameSceneSizeBytes", GameplaySeams::kGameSceneSizeBytes);

    g.ui_layer_song_offset = off("GameplaySeams.UILayerSongOffset", GameplaySeams::kUILayerSongOffset);
    g.ui_layer_difficulty_offset =
        off("GameplaySeams.UILayerDifficultyOffset", GameplaySeams::kUILayerDifficultyOffset);
    g.ui_layer_pause_button_offset =
        off("GameplaySeams.UILayerPauseButtonOffset", GameplaySeams::kUILayerPauseButtonOffset);
    g.background_hp_bar_offset = off("GameplaySeams.BackgroundHpBarOffset", GameplaySeams::kBackgroundHpBarOffset);
    g.track_base_sprite_offset = off("GameplaySeams.TrackBaseSpriteOffset", GameplaySeams::kTrackBaseSpriteOffset);
    g.background_image_sprite_offset =
        off("GameplaySeams.BackgroundImageSpriteOffset", GameplaySeams::kBackgroundImageSpriteOffset);
    g.sprite_quad_offset = off("GraphicsMediaSignatures.SpriteQuadOffset", GraphicsMediaSignatures::kSpriteQuadOffset);

    g.visual_handler_game_model_offset =
        off("GameplaySeams.VisualHandlerGameModelOffset", GameplaySeams::kVisualHandlerGameModelOffset);
    g.visual_handler_camera_ctrl_offset =
        off("GameplaySeams.VisualHandlerCameraCtrlOffset", GameplaySeams::kVisualHandlerCameraCtrlOffset);
    g.visual_handler_track_layer_offset =
        off("GameplaySeams.VisualHandlerTrackLayerOffset", GameplaySeams::kVisualHandlerTrackLayerOffset);
    g.visual_handler_logic_chart_offset =
        off("GameplaySeams.VisualHandlerLogicChartOffset", GameplaySeams::kVisualHandlerLogicChartOffset);
    g.visual_handler_track_alpha_offset =
        off("GameplaySeams.VisualHandlerTrackAlphaOffset", GameplaySeams::kVisualHandlerTrackAlphaOffset);

    g.replay_queue_vec_begin_offset =
        off("GameplaySeams.ReplayQueueVecBeginOffset", GameplaySeams::kReplayQueueVecBeginOffset);
    g.replay_queue_vec_end_offset =
        off("GameplaySeams.ReplayQueueVecEndOffset", GameplaySeams::kReplayQueueVecEndOffset);
    g.replay_queue_cursor_offset =
        off("GameplaySeams.ReplayQueueCursorOffset", GameplaySeams::kReplayQueueCursorOffset);
    g.replay_queue_entry_stride = off("GameplaySeams.ReplayQueueEntryStride", GameplaySeams::kReplayQueueEntryStride);

    g.track_layer_size_bytes = off("GameplaySeams.TrackLayerSizeBytes", GameplaySeams::kTrackLayerSizeBytes);
    g.track_layer_camera_offset = off("GameplaySeams.TrackLayerCameraOffset", GameplaySeams::kTrackLayerCameraOffset);
    g.track_layer_flag_3c0_offset =
        off("GameplaySeams.TrackLayerFlag3C0Offset", GameplaySeams::kTrackLayerFlag3C0Offset);
    g.track_layer_tail_3c4_offset =
        off("GameplaySeams.TrackLayerTail3C4Offset", GameplaySeams::kTrackLayerTail3C4Offset);

    g.game_camera_controller_offset =
        off("GameplaySeams.GameCameraControllerOffset", GameplaySeams::kGameCameraControllerOffset);
    g.game_logic_chart_offset = off("GameplaySeams.GameLogicChartOffset", GameplaySeams::kGameLogicChartOffset);
    g.game_timeline_offset = off("GameplaySeams.GameTimelineOffset", GameplaySeams::kGameTimelineOffset);
    g.game_state_offset = off("GameplaySeams.GameStateOffset", GameplaySeams::kGameStateOffset);
    g.game_delegate_offset = off("GameplaySeams.GameDelegateOffset", GameplaySeams::kGameDelegateOffset);
    g.game_current_effective_bpm_offset =
        off("GameplaySeams.GameCurrentEffectiveBpmOffset", GameplaySeams::kGameCurrentEffectiveBpmOffset);
    g.game_current_raw_bpm_offset =
        off("GameplaySeams.GameCurrentRawBpmOffset", GameplaySeams::kGameCurrentRawBpmOffset);
    g.game_enwiden_cam_start_ms_offset =
        off("GameplaySeams.GameEnwidenCamStartMsOffset", GameplaySeams::kGameEnwidenCamStartMsOffset);
    g.game_enwiden_cam_enable_offset =
        off("GameplaySeams.GameEnwidenCamEnableOffset", GameplaySeams::kGameEnwidenCamEnableOffset);
    g.game_enwiden_cam_dur_ms_offset =
        off("GameplaySeams.GameEnwidenCamDurMsOffset", GameplaySeams::kGameEnwidenCamDurMsOffset);
    g.game_enwiden_cam_factor_offset =
        off("GameplaySeams.GameEnwidenCamFactorOffset", GameplaySeams::kGameEnwidenCamFactorOffset);
    g.game_enwiden_cam_prev_factor_offset =
        off("GameplaySeams.GameEnwidenCamPrevFactorOffset", GameplaySeams::kGameEnwidenCamPrevFactorOffset);
    g.game_enwiden_lane_start_ms_offset =
        off("GameplaySeams.GameEnwidenLaneStartMsOffset", GameplaySeams::kGameEnwidenLaneStartMsOffset);
    g.game_enwiden_lane_enable_offset =
        off("GameplaySeams.GameEnwidenLaneEnableOffset", GameplaySeams::kGameEnwidenLaneEnableOffset);
    g.game_enwiden_lane_dur_ms_offset =
        off("GameplaySeams.GameEnwidenLaneDurMsOffset", GameplaySeams::kGameEnwidenLaneDurMsOffset);
    g.game_extra_lanes_alpha_offset =
        off("GameplaySeams.GameExtraLanesAlphaOffset", GameplaySeams::kGameExtraLanesAlphaOffset);
    g.game_flag_78_offset = off("GameplaySeams.GameFlag78Offset", GameplaySeams::kGameFlag78Offset);
    g.game_notes_vector_begin_offset =
        off("GameplaySeams.GameNotesVectorBeginOffset", GameplaySeams::kGameNotesVectorBeginOffset);
    g.game_notes_vector_end_offset =
        off("GameplaySeams.GameNotesVectorEndOffset", GameplaySeams::kGameNotesVectorEndOffset);
    g.game_active_touches_begin_offset =
        off("GameplaySeams.GameActiveTouchesBeginOffset", GameplaySeams::kGameActiveTouchesBeginOffset);
    g.game_active_touches_end_offset =
        off("GameplaySeams.GameActiveTouchesEndOffset", GameplaySeams::kGameActiveTouchesEndOffset);
    g.game_active_touch_stride = off("GameplaySeams.GameActiveTouchStride", GameplaySeams::kGameActiveTouchStride);
    g.game_active_touch_ptr_offset =
        off("AdvancedInputSignatures.ActiveTouchRecordTouchPtrOff", AdvancedInputSignatures::kActiveTouchRecordTouchPtrOff);
    g.game_active_touch_alive_offset =
        off("GameplaySeams.GameActiveTouchAliveOffset", GameplaySeams::kGameActiveTouchAliveOffset);
    g.game_is_paused_offset = off("GameplaySeams.GameIsPausedOffset", GameplaySeams::kGameIsPausedOffset);
    g.game_input_bypass_offset =
        off("AdvancedInputSignatures.GameModelInputBypassOffset", AdvancedInputSignatures::kGameModelInputBypassOffset);
    g.game_flag_13d_offset = off("GameplaySeams.GameFlag13DOffset", GameplaySeams::kGameFlag13DOffset);

    g.cocos_touch_id_offset = off("AdvancedInputSignatures.CocosTouchIdOffset", AdvancedInputSignatures::kCocosTouchIdOffset);
    g.cocos_touch_point_x_offset =
        off("AdvancedInputSignatures.CocosTouchPointXOffset", AdvancedInputSignatures::kCocosTouchPointXOffset);
    g.cocos_touch_point_y_offset =
        off("AdvancedInputSignatures.CocosTouchPointYOffset", AdvancedInputSignatures::kCocosTouchPointYOffset);

    g.logic_chart_parse_aff_slot = slot("GameplaySeams.LogicChartParseAffSlot", GameplaySeams::kLogicChartParseAffSlot);
    g.logic_chart_song_id_ptr_offset =
        off("ChartCompilationSignatures.LogicChartSongIdPtrOffset", ChartCompilationSignatures::kLogicChartSongIdPtrOffset);
    g.logic_chart_all_notes_begin_offset =
        off("GameplaySeams.LogicChartAllNotesBeginOffset", GameplaySeams::kLogicChartAllNotesBeginOffset);
    g.logic_chart_all_notes_end_offset =
        off("GameplaySeams.LogicChartAllNotesEndOffset", GameplaySeams::kLogicChartAllNotesEndOffset);
    g.logic_chart_timing_vecs_begin_offset =
        off("GameplaySeams.LogicChartTimingVecsBeginOffset", GameplaySeams::kLogicChartTimingVecsBeginOffset);
    g.logic_chart_timing_vecs_end_offset =
        off("GameplaySeams.LogicChartTimingVecsEndOffset", GameplaySeams::kLogicChartTimingVecsEndOffset);
    g.logic_chart_timing_grp_begin_offset =
        off("GameplaySeams.LogicChartTimingGrpBeginOffset", GameplaySeams::kLogicChartTimingGrpBeginOffset);
    g.logic_chart_timing_grp_end_offset =
        off("GameplaySeams.LogicChartTimingGrpEndOffset", GameplaySeams::kLogicChartTimingGrpEndOffset);
    g.timing_group_hidden_flag_offset =
        off("GameplaySeams.TimingGroupHiddenFlagOffset", GameplaySeams::kTimingGroupHiddenFlagOffset);
    g.logic_chart_arc_groups_begin_offset =
        off("GameplaySeams.LogicChartArcGroupsBeginOffset", GameplaySeams::kLogicChartArcGroupsBeginOffset);
    g.logic_chart_arc_groups_end_offset =
        off("GameplaySeams.LogicChartArcGroupsEndOffset", GameplaySeams::kLogicChartArcGroupsEndOffset);
    g.logic_chart_max_note_ms_offset =
        off("GameplaySeams.LogicChartMaxNoteMsOffset", GameplaySeams::kLogicChartMaxNoteMsOffset);
    g.logic_chart_audio_offset_offset =
        off("GameplaySeams.LogicChartAudioOffsetOffset", GameplaySeams::kLogicChartAudioOffsetOffset);
    g.logic_chart_timing_density_offset =
        off("GameplaySeams.LogicChartTimingDensityOffset", GameplaySeams::kLogicChartTimingDensityOffset);
    g.logic_chart_is_mirror_offset =
        off("GameplaySeams.LogicChartIsMirrorOffset", GameplaySeams::kLogicChartIsMirrorOffset);
    g.logic_chart_custom_mirror_map_flag_offset =
        off("GameplaySeams.LogicChartCustomMirrorMapFlagOffset", GameplaySeams::kLogicChartCustomMirrorMapFlagOffset);
    g.logic_chart_note_speed_offset =
        off("GameplaySeams.LogicChartNoteSpeedOffset", GameplaySeams::kLogicChartNoteSpeedOffset);
    g.logic_chart_scroll_factor_offset =
        off("GameplaySeams.LogicChartScrollFactorOffset", GameplaySeams::kLogicChartScrollFactorOffset);
    g.logic_chart_sky_input_flip_offset =
        off("GameplaySeams.LogicChartSkyInputFlipOffset", GameplaySeams::kLogicChartSkyInputFlipOffset);
    g.logic_chart_preserve_extra_arc_color_offset =
        off("GameplaySeams.LogicChartPreserveExtraArcColorOffset", GameplaySeams::kLogicChartPreserveExtraArcColorOffset);

    g.logic_timing_event_start_ms_offset =
        off("GameplaySeams.LogicTimingEventStartMsOffset", GameplaySeams::kLogicTimingEventStartMsOffset);
    g.logic_timing_event_end_ms_offset =
        off("GameplaySeams.LogicTimingEventEndMsOffset", GameplaySeams::kLogicTimingEventEndMsOffset);
    g.logic_timing_event_eff_bpm_offset =
        off("GameplaySeams.LogicTimingEventEffBpmOffset", GameplaySeams::kLogicTimingEventEffBpmOffset);
    g.logic_timing_event_beats_offset =
        off("GameplaySeams.LogicTimingEventBeatsOffset", GameplaySeams::kLogicTimingEventBeatsOffset);
    g.logic_timing_event_raw_bpm_offset =
        off("GameplaySeams.LogicTimingEventRawBpmOffset", GameplaySeams::kLogicTimingEventRawBpmOffset);
    g.logic_timing_event_sec_per_beat_offset =
        off("GameplaySeams.LogicTimingEventSecPerBeatOff", GameplaySeams::kLogicTimingEventSecPerBeatOff);

    g.logic_note_expected_slots = slot("GameplaySeams.LogicNoteExpectedSlots", GameplaySeams::kLogicNoteExpectedSlots);
    g.logic_long_note_expected_slots =
        slot("GameplaySeams.LogicLongNoteExpectedSlots", GameplaySeams::kLogicLongNoteExpectedSlots);
    g.logic_note_update_slot = slot("GameplaySeams.LogicNoteUpdateSlot", GameplaySeams::kLogicNoteUpdateSlot);
    g.logic_long_note_on_held_slot =
        slot("GameplaySeams.LogicLongNoteOnHeldSlot", GameplaySeams::kLogicLongNoteOnHeldSlot);

    g.logic_note_missed_flag_offset =
        off("GameplaySeams.LogicNoteMissedFlagOffset", GameplaySeams::kLogicNoteMissedFlagOffset);
    g.logic_note_judged_flag_offset =
        off("GameplaySeams.LogicNoteJudgedFlagOffset", GameplaySeams::kLogicNoteJudgedFlagOffset);
    g.logic_note_judge_result_offset =
        off("GameplaySeams.LogicNoteJudgeResultOffset", GameplaySeams::kLogicNoteJudgeResultOffset);
    g.logic_note_timing_group_offset =
        off("GameplaySeams.LogicNoteTimingGroupOffset", GameplaySeams::kLogicNoteTimingGroupOffset);
    g.logic_note_start_time_ms_offset =
        off("GameplaySeams.LogicNoteStartTimeMsOffset", GameplaySeams::kLogicNoteStartTimeMsOffset);
    g.logic_note_end_time_ms_offset =
        off("GameplaySeams.LogicNoteEndTimeMsOffset", GameplaySeams::kLogicNoteEndTimeMsOffset);
    g.logic_note_start_pos_offset =
        off("GameplaySeams.LogicNoteStartPosOffset", GameplaySeams::kLogicNoteStartPosOffset);
    g.logic_note_end_pos_offset = off("GameplaySeams.LogicNoteEndPosOffset", GameplaySeams::kLogicNoteEndPosOffset);
    g.logic_note_progress_z_offset =
        off("ChartCompilationSignatures.LogicNoteProgressZOffset", ChartCompilationSignatures::kLogicNoteProgressZOffset);
    g.logic_note_render_note_offset =
        off("GameplaySeams.LogicNoteRenderNoteOffset", GameplaySeams::kLogicNoteRenderNoteOffset);
    g.logic_note_timing_event_offset =
        off("GameplaySeams.LogicNoteTimingEventOffset", GameplaySeams::kLogicNoteTimingEventOffset);
    g.logic_note_timing_group_idx_offset =
        off("GameplaySeams.LogicNoteTimingGroupIdxOffset", GameplaySeams::kLogicNoteTimingGroupIdxOffset);
    g.logic_note_active_flag_offset =
        off("GameplaySeams.LogicNoteActiveFlagOffset", GameplaySeams::kLogicNoteActiveFlagOffset);
    g.logic_note_group_hidden_offset =
        off("GameplaySeams.LogicNoteGroupHiddenOffset", GameplaySeams::kLogicNoteGroupHiddenOffset);
    g.logic_note_id_offset = off("GameplaySeams.LogicNoteIdOffset", GameplaySeams::kLogicNoteIdOffset);

    g.logic_long_note_held_flag0_offset =
        off("GameplaySeams.LogicLongNoteHeldFlag0Offset", GameplaySeams::kLogicLongNoteHeldFlag0Offset);
    g.logic_long_note_held_flag1_offset =
        off("GameplaySeams.LogicLongNoteHeldFlag1Offset", GameplaySeams::kLogicLongNoteHeldFlag1Offset);
    g.logic_long_note_ticked_flag_offset =
        off("GameplaySeams.LogicLongNoteTickedFlagOffset", GameplaySeams::kLogicLongNoteTickedFlagOffset);
    g.logic_long_note_judge_pts_begin_offset =
        off("GameplaySeams.LogicLongNoteJudgePtsBeginOff", GameplaySeams::kLogicLongNoteJudgePtsBeginOff);
    g.logic_long_note_judge_pts_end_offset =
        off("GameplaySeams.LogicLongNoteJudgePtsEndOff", GameplaySeams::kLogicLongNoteJudgePtsEndOff);
    g.logic_long_note_judge_pt_stride =
        off("GameplaySeams.LogicLongNoteJudgePtStride", GameplaySeams::kLogicLongNoteJudgePtStride);
    g.logic_long_note_judge_pt_time_offset =
        off("GameplaySeams.LogicLongNoteJudgePtTimeOff", GameplaySeams::kLogicLongNoteJudgePtTimeOff);
    g.logic_long_note_judge_pt_judged_offset =
        off("GameplaySeams.LogicLongNoteJudgePtJudgedOff", GameplaySeams::kLogicLongNoteJudgePtJudgedOff);
    g.logic_hold_touched_flag_offset =
        off("GameplaySeams.LogicHoldTouchedFlagOffset", GameplaySeams::kLogicHoldTouchedFlagOffset);

    g.logic_arc_group_lock_flag0_offset =
        off("GameplaySeams.LogicArcGroupLockFlag0Offset", GameplaySeams::kLogicArcGroupLockFlag0Offset);
    g.logic_arc_group_lock_flag1_offset =
        off("GameplaySeams.LogicArcGroupLockFlag1Offset", GameplaySeams::kLogicArcGroupLockFlag1Offset);
    g.logic_arc_group_lock_flag2_offset =
        off("GameplaySeams.LogicArcGroupLockFlag2Offset", GameplaySeams::kLogicArcGroupLockFlag2Offset);
    g.logic_arc_group_lock_expire_ms_offset =
        off("GameplaySeams.LogicArcGroupLockExpireMsOffset", GameplaySeams::kLogicArcGroupLockExpireMsOffset);
    g.logic_arc_group_touched_frame_offset =
        off("GameplaySeams.LogicArcGroupTouchedFrameOffset", GameplaySeams::kLogicArcGroupTouchedFrameOffset);
    g.logic_arc_group_holding_offset =
        off("GameplaySeams.LogicArcGroupHoldingOffset", GameplaySeams::kLogicArcGroupHoldingOffset);
    g.logic_arc_group_highlight_timer_offset =
        off("GameplaySeams.LogicArcGroupHighlightTimerOff", GameplaySeams::kLogicArcGroupHighlightTimerOff);
    g.logic_arc_group_last_touch_ms_offset =
        off("GameplaySeams.LogicArcGroupLastTouchMsOffset", GameplaySeams::kLogicArcGroupLastTouchMsOffset);

    g.logic_camera_control_dur_ms_offset =
        off("GameplaySeams.LogicCameraControlDurMsOffset", GameplaySeams::kLogicCameraControlDurMsOffset);
    g.logic_scene_control_type_offset =
        off("GameplaySeams.LogicSceneControlTypeOffset", GameplaySeams::kLogicSceneControlTypeOffset);
    g.logic_scene_control_param1_offset =
        off("GameplaySeams.LogicSceneControlParam1Offset", GameplaySeams::kLogicSceneControlParam1Offset);
    g.logic_scene_control_param2_offset =
        off("GameplaySeams.LogicSceneControlParam2Offset", GameplaySeams::kLogicSceneControlParam2Offset);

    g.logic_arc_void_type_offset = off("GameplaySeams.LogicArcVoidTypeOffset", GameplaySeams::kLogicArcVoidTypeOffset);
    g.logic_arc_color_state_offset = off(
        "GameplaySeams.LogicArcColorStateOffset",
        g.logic_arc_void_type_offset +
            (GameplaySeams::kLogicArcColorStateOffset - GameplaySeams::kLogicArcVoidTypeOffset));
    g.logic_arc_start_y_factor_offset =
        off("GameplaySeams.LogicArcStartYFactorOffset", GameplaySeams::kLogicArcStartYFactorOffset);
    g.logic_arc_end_y_factor_offset =
        off("GameplaySeams.LogicArcEndYFactorOffset", GameplaySeams::kLogicArcEndYFactorOffset);
    g.logic_arc_touch_point_offset =
        off("GameplaySeams.LogicArcTouchPointOffset", GameplaySeams::kLogicArcTouchPointOffset);
    g.logic_arc_group_ptr_offset = off(
        "GameplaySeams.LogicArcGroupPtrOffset",
        g.logic_arc_touch_point_offset +
            (GameplaySeams::kLogicArcGroupPtrOffset - GameplaySeams::kLogicArcTouchPointOffset));
    g.logic_arc_arctaps_begin_offset =
        off("GameplaySeams.LogicArcArcTapsBeginOffset", GameplaySeams::kLogicArcArcTapsBeginOffset);
    g.logic_arc_arctaps_end_offset =
        off("GameplaySeams.LogicArcArcTapsEndOffset", GameplaySeams::kLogicArcArcTapsEndOffset);
    g.logic_arc_color_offset = off("GameplaySeams.LogicArcColorOffset", GameplaySeams::kLogicArcColorOffset);
    g.logic_arctap_world_pos_offset =
        off("GameplaySeams.LogicArcTapWorldPosOffset", GameplaySeams::kLogicArcTapWorldPosOffset);
    g.arc_color_state_red_timer_offset =
        off("GameplaySeams.ArcColorStateRedTimerOffset", GameplaySeams::kArcColorStateRedTimerOffset);
    g.arc_color_state_red_start_offset =
        off("GameplaySeams.ArcColorStateRedStartOffset", GameplaySeams::kArcColorStateRedStartOffset);

    g.note_pos_x_offset = off("GameplaySeams.NotePosXOffset", GameplaySeams::kNotePosXOffset);
    g.note_pos_y_offset = off("GameplaySeams.NotePosYOffset", GameplaySeams::kNotePosYOffset);
    g.note_pos_lane_offset = off("GameplaySeams.NotePosLaneOffset", GameplaySeams::kNotePosLaneOffset);
    g.note_pos_touch_lane_offset = off("GameplaySeams.NotePosTouchLaneOffset", GameplaySeams::kNotePosTouchLaneOffset);
    g.note_pos_sky_touch_offset = off("GameplaySeams.NotePosSkyTouchOffset", GameplaySeams::kNotePosSkyTouchOffset);

    g.render_note_expected_slots =
        slot("GameplaySeams.RenderNoteExpectedSlots", GameplaySeams::kRenderNoteExpectedSlots);
    g.render_note_get_logic_note_slot =
        slot("GameplaySeams.RenderNoteGetLogicNoteSlot", GameplaySeams::kRenderNoteGetLogicNoteSlot);
    g.render_note_update_pos_slot =
        slot("GameplaySeams.RenderNoteUpdatePosSlot", GameplaySeams::kRenderNoteUpdatePosSlot);
    g.render_note_update_slot = slot("GameplaySeams.RenderNoteUpdateSlot", GameplaySeams::kRenderNoteUpdateSlot);
    g.render_arc_enable_clip_slot =
        slot("GameplaySeams.RenderArcEnableClipSlot", GameplaySeams::kRenderArcEnableClipSlot);
    g.render_note_judge_x_offset = off("GameplaySeams.RenderNoteJudgeXOffset", GameplaySeams::kRenderNoteJudgeXOffset);
    g.render_note_judge_y_offset = off("GameplaySeams.RenderNoteJudgeYOffset", GameplaySeams::kRenderNoteJudgeYOffset);
    g.render_note_logic_note_offset =
        off("GameplaySeams.RenderNoteLogicNoteOffset", GameplaySeams::kRenderNoteLogicNoteOffset);
    g.render_arc_body_node_offset =
        off("GameplaySeams.RenderArcBodyNodeOffset", GameplaySeams::kRenderArcBodyNodeOffset);
    g.render_arc_mesh_child_offset =
        off("ChartCompilationSignatures.RenderArcMeshChildOffset", ChartCompilationSignatures::kRenderArcMeshChildOffset);
    g.render_arc_head_node_offset =
        off("GameplaySeams.RenderArcHeadNodeOffset", GameplaySeams::kRenderArcHeadNodeOffset);
    g.render_arctap_model_offset =
        off("GameplaySeams.RenderArcTapModelOffset", GameplaySeams::kRenderArcTapModelOffset);
    g.render_arc_cap_sprite_offset =
        off("GameplaySeams.RenderArcCapSpriteOffset", GameplaySeams::kRenderArcCapSpriteOffset);
    g.render_arctap_ground_shadow_offset =
        off("GameplaySeams.RenderArcTapGroundShadowOffset", GameplaySeams::kRenderArcTapGroundShadowOffset);
    g.render_arctap_maya_hidden_offset =
        off("ChartCompilationSignatures.RenderArcTapMayaHiddenOffset", ChartCompilationSignatures::kRenderArcTapMayaHiddenOffset);

    g.timeline_start_mono_ms_offset =
        off("GameplaySeams.TimelineStartMonoMsOffset", GameplaySeams::kTimelineStartMonoMsOffset);
    g.timeline_override_ms_offset =
        off("GameplaySeams.TimelineOverrideMsOffset", GameplaySeams::kTimelineOverrideMsOffset);
    g.timeline_paused_time_base_offset =
        off("GameplaySeams.TimelinePausedTimeBaseOffset", GameplaySeams::kTimelinePausedTimeBaseOffset);
    g.timeline_audio_offset_ms_offset =
        off("GameplaySeams.TimelineAudioOffsetMsOffset", GameplaySeams::kTimelineAudioOffsetMsOffset);
    g.timeline_use_override_offset =
        off("GameplaySeams.TimelineUseOverrideOffset", GameplaySeams::kTimelineUseOverrideOffset);
    g.timeline_audio_started_offset =
        off("GameplaySeams.TimelineAudioStartedOffset", GameplaySeams::kTimelineAudioStartedOffset);
    g.timeline_raw_audio_ms_offset =
        off("GameplaySeams.TimelineRawAudioMsOffset", GameplaySeams::kTimelineRawAudioMsOffset);
    g.timeline_audio_start_chart_ms_offset =
        off("GameplaySeams.TimelineAudioStartChartMsOffset", GameplaySeams::kTimelineAudioStartChartMsOffset);
    if (b.verified_layout && profile) {
        g.timeline_music_start_offset = off("GameplaySeams.TimelineMusicStartOffset", 0);
    }
    g.clock_origin_offset = off("GameplayTimelineOffsets.ClockOriginOffset", GameplayTimelineOffsets::kClockOriginOffset);
    g.clock_current_offset =
        off("GameplayTimelineOffsets.ClockCurrentOffset", GameplayTimelineOffsets::kClockCurrentOffset);
    g.clock_reference_offset =
        off("GameplayTimelineOffsets.ClockReferenceOffset", GameplayTimelineOffsets::kClockReferenceOffset);
    g.clock_offset_field = off("GameplayTimelineOffsets.ClockOffsetField", GameplayTimelineOffsets::kClockOffsetField);
    g.clock_frozen_offset = off("GameplayTimelineOffsets.ClockFrozenOffset", GameplayTimelineOffsets::kClockFrozenOffset);
    g.clock_arrived_offset =
        off("GameplayTimelineOffsets.ClockArrivedOffset", GameplayTimelineOffsets::kClockArrivedOffset);
    g.clock_seek_offset = off("GameplayTimelineOffsets.ClockSeekOffset", GameplayTimelineOffsets::kClockSeekOffset);

    g.score_state_max_combo_offset =
        off("GameplaySeams.GameStateMaxComboOffset", GameplaySeams::kGameStateMaxComboOffset);
    g.score_state_score_offset = off("GameplaySeams.GameStateScoreOffset", GameplaySeams::kGameStateScoreOffset);
    g.score_state_score_shadow_offset =
        off("GameplaySeams.GameStateScoreShadowOffset", GameplaySeams::kGameStateScoreShadowOffset);
    g.score_state_hp_offset = off("GameplaySeams.GameStateHpOffset", GameplaySeams::kGameStateHpOffset);
    g.score_state_initial_hp_offset =
        off("GameplaySeams.GameStateInitialHpOffset", GameplaySeams::kGameStateInitialHpOffset);
    g.score_state_combo_offset = off("GameplaySeams.GameStateComboOffset", GameplaySeams::kGameStateComboOffset);
    g.score_state_max_pure_offset = off("GameplaySeams.GameStateMaxPureOffset", GameplaySeams::kGameStateMaxPureOffset);
    g.score_state_pure_offset = off("GameplaySeams.GameStatePureOffset", GameplaySeams::kGameStatePureOffset);
    g.score_state_far_offset = off("GameplaySeams.GameStateFarOffset", GameplaySeams::kGameStateFarOffset);
    g.score_state_lost_offset = off("GameplaySeams.GameStateLostOffset", GameplaySeams::kGameStateLostOffset);
    g.score_state_max_pure_shadow_offset =
        off("GameplaySeams.GameStateMaxPureShadowOffset", GameplaySeams::kGameStateMaxPureShadowOffset);
    g.score_state_pure_shadow_offset =
        off("GameplaySeams.GameStatePureShadowOffset", GameplaySeams::kGameStatePureShadowOffset);
    g.score_state_far_shadow_offset =
        off("GameplaySeams.GameStateFarShadowOffset", GameplaySeams::kGameStateFarShadowOffset);
    g.score_state_far_late_offset = off("GameplaySeams.GameStateFarLateOffset", GameplaySeams::kGameStateFarLateOffset);
    g.score_state_far_early_offset =
        off("GameplaySeams.GameStateFarEarlyOffset", GameplaySeams::kGameStateFarEarlyOffset);
    g.score_state_pure_late_offset =
        off("GameplaySeams.GameStatePureLateOffset", GameplaySeams::kGameStatePureLateOffset);
    g.score_state_pure_early_offset =
        off("GameplaySeams.GameStatePureEarlyOffset", GameplaySeams::kGameStatePureEarlyOffset);
    g.score_state_final_score_ptr_offset =
        off("GameplaySeams.GameStateFinalScorePtrOffset", GameplaySeams::kGameStateFinalScorePtrOffset);
    g.score_state_partner_combo_trig_offset =
        off("GameplaySeams.GameStatePartnerComboTrigOffset", GameplaySeams::kGameStatePartnerComboTrigOffset);
    g.score_state_delta_sum_offset =
        off("GameplaySeams.GameStateDeltaSumOffset", GameplaySeams::kGameStateDeltaSumOffset);
    g.score_state_timed_count_offset =
        off("GameplaySeams.GameStateTimedCountOffset", GameplaySeams::kGameStateTimedCountOffset);
    g.score_state_lifebar_active_idx_offset =
        off("GameplaySeams.GameStateLifeBarActiveIdxOffset", GameplaySeams::kGameStateLifeBarActiveIdxOffset);
    g.score_state_lifebar_vec_begin_offset =
        off("GameplaySeams.GameStateLifeBarVecBeginOffset", GameplaySeams::kGameStateLifeBarVecBeginOffset);
    g.score_state_lifebar_vec_end_offset =
        off("GameplaySeams.GameStateLifeBarVecEndOffset", GameplaySeams::kGameStateLifeBarVecEndOffset);
    g.lifebar_state_hp_offset =
        off("GameplaySeams.LifeBarStateHpOffset", GameplaySeams::kLifeBarStateHpOffset);
    g.lifebar_state_initial_hp_offset =
        off("GameplaySeams.LifeBarStateInitialHpOffset", GameplaySeams::kLifeBarStateInitialHpOffset);

    g.special_scene_modifier_base_slots =
        slot("GameplaySeams.SpecialSceneModifierBaseSlots", GameplaySeams::kSpecialSceneModifierBaseSlots);
    g.special_scene_anomaly_tick_slot =
        slot("GameplaySeams.SpecialSceneAnomalyTickSlot", GameplaySeams::kSpecialSceneAnomalyTickSlot);
    g.special_scene_anomaly_trigger_slot =
        slot("GameplaySeams.SpecialSceneAnomalyTriggerSlot", GameplaySeams::kSpecialSceneAnomalyTriggerSlot);
    g.special_scene_audio_fade_slot =
        slot("GameplaySeams.SpecialSceneAudioFadeSlot", GameplaySeams::kSpecialSceneAudioFadeSlot);
    g.special_scene_finish_delay_slot =
        slot("GameplaySeams.SpecialSceneFinishDelaySlot", GameplaySeams::kSpecialSceneFinishDelaySlot);

    g.token_global_rva = rva("ChartCompilationSignatures.TokenGlobalRva", ChartCompilationSignatures::kTokenGlobalRva);
    g.descriptor_lparen_rva =
        rva("ChartCompilationSignatures.DescriptorLParenRva", ChartCompilationSignatures::kDescriptorLParenRva);
    g.descriptor_rparen_rva =
        rva("ChartCompilationSignatures.DescriptorRParenRva", ChartCompilationSignatures::kDescriptorRParenRva);
    g.descriptor_comma_rva =
        rva("ChartCompilationSignatures.DescriptorCommaRva", ChartCompilationSignatures::kDescriptorCommaRva);
    g.descriptor_semicolon_rva =
        rva("ChartCompilationSignatures.DescriptorSemicolonRva", ChartCompilationSignatures::kDescriptorSemicolonRva);
    g.timing_event_vtable_rva =
        rva("ChartCompilationSignatures.TimingEventVtableRva", ChartCompilationSignatures::kTimingEventVtableRva);
    g.ast_notes_vec_offset =
        off("ChartCompilationSignatures.AstNotesVecOffset", ChartCompilationSignatures::kAstNotesVecOffset);
    g.ast_timing_groups_vec_offset =
        off("ChartCompilationSignatures.AstTimingGroupsVecOffset", ChartCompilationSignatures::kAstTimingGroupsVecOffset);

    // SongSelectSeams
    b.song_select.expected_slots = slot("SongSelectSeams.SongSelectExpectedSlots", SongSelectSeams::kSongSelectExpectedSlots);
    b.song_select.on_diff_changed_slot =
        slot("SongSelectSeams.SongSelectOnDiffChangedSlot", SongSelectSeams::kSongSelectOnDiffChangedSlot);
    b.song_select.song_selected_slot =
        slot("SongSelectSeams.SongSelectSongSelectedSlot", SongSelectSeams::kSongSelectSongSelectedSlot);
    b.song_select.select_song_slot =
        slot("SongSelectSeams.SongSelectSelectSongSlot", SongSelectSeams::kSongSelectSelectSongSlot);
    b.song_select.selected_song_ptr_offset =
        off("SongSelectSeams.SelectedSongPtrOffset", SongSelectSeams::kSelectedSongPtrOffset);
    b.song_select.selected_difficulty_offset =
        off("SongSelectSeams.SelectedDifficultyOffset", SongSelectSeams::kSelectedDifficultyOffset);
    b.song_select.song_id_string_offset =
        off("SongSelectSeams.SongIdStringOffset", SongSelectSeams::kSongIdStringOffset);
    b.song_select.game_manager_song_db_offset =
        off("SongSelectSeams.GameManagerSongDbOffset", SongSelectSeams::kGameManagerSongDbOffset);

    // LiveCatalogOffsets
    auto& lc = b.live_catalog;
    lc.game_manager_singleton_rva =
        rva("LiveCatalogOffsets.GameManagerSingletonRva", LiveCatalogOffsets::kGameManagerSingletonRva);
    lc.game_manager_catalogue_offset =
        off("LiveCatalogOffsets.GameManagerCatalogueOffset", LiveCatalogOffsets::kGameManagerCatalogueOffset);
    lc.temp_catalogue_size = off("LiveCatalogOffsets.TempCatalogueSize", LiveCatalogOffsets::kTempCatalogueSize);
    lc.songs_order_vector_offset =
        off("LiveCatalogOffsets.SongsOrderVectorOffset", LiveCatalogOffsets::kSongsOrderVectorOffset);
    lc.songs_by_id_tree_offset =
        off("LiveCatalogOffsets.SongsByIdTreeOffset", LiveCatalogOffsets::kSongsByIdTreeOffset);
    lc.songs_by_idx_tree_offset =
        off("LiveCatalogOffsets.SongsByIdxTreeOffset", LiveCatalogOffsets::kSongsByIdxTreeOffset);
    lc.packs_order_vector_offset =
        off("LiveCatalogOffsets.PacksOrderVectorOffset", LiveCatalogOffsets::kPacksOrderVectorOffset);
    lc.packs_by_id_tree_offset =
        off("LiveCatalogOffsets.PacksByIdTreeOffset", LiveCatalogOffsets::kPacksByIdTreeOffset);
    lc.favorites_by_id_tree_offset =
        off("LiveCatalogOffsets.FavoritesByIdTreeOffset", LiveCatalogOffsets::kFavoritesByIdTreeOffset);
    lc.pack_ordinal_offset = off("LiveCatalogOffsets.PackOrdinalOffset", LiveCatalogOffsets::kPackOrdinalOffset);
    lc.pack_id_offset = off("LiveCatalogOffsets.PackIdOffset", LiveCatalogOffsets::kPackIdOffset);
    lc.song_id_offset = off("LiveCatalogOffsets.SongIdOffset", LiveCatalogOffsets::kSongIdOffset);
    lc.song_idx_offset = off("LiveCatalogOffsets.SongIdxOffset", LiveCatalogOffsets::kSongIdxOffset);
    lc.song_no_index_sentinel = LiveCatalogOffsets::kSongNoIndexSentinel;
    lc.song_bg_offset = off("LiveCatalogOffsets.SongBgOffset", LiveCatalogOffsets::kSongBgOffset);
    lc.song_bg_inverse_offset = off("LiveCatalogOffsets.SongBgInverseOffset", LiveCatalogOffsets::kSongBgInverseOffset);
    lc.song_pack_ptr_offset = off("LiveCatalogOffsets.SongPackPtrOffset", LiveCatalogOffsets::kSongPackPtrOffset);
    lc.song_diff_ptrs_offset = off("LiveCatalogOffsets.SongDiffPtrsOffset", LiveCatalogOffsets::kSongDiffPtrsOffset);
    lc.song_diff_present_offset =
        off("LiveCatalogOffsets.SongDiffPresentOffset", LiveCatalogOffsets::kSongDiffPresentOffset);
    lc.diff_unlock_ptr_offset = off("LiveCatalogOffsets.DiffUnlockPtrOffset", LiveCatalogOffsets::kDiffUnlockPtrOffset);
    lc.unlock_object_size = off("LiveCatalogOffsets.UnlockObjectSize", LiveCatalogOffsets::kUnlockObjectSize);
    lc.diff_bg_offset = off("LiveCatalogOffsets.DiffBgOffset", LiveCatalogOffsets::kDiffBgOffset);
    lc.diff_bg_inverse_offset = off("LiveCatalogOffsets.DiffBgInverseOffset", LiveCatalogOffsets::kDiffBgInverseOffset);
    lc.diff_rating_class_offset =
        off("LiveCatalogOffsets.DiffRatingClassOffset", LiveCatalogOffsets::kDiffRatingClassOffset);
    lc.song_list_state_handle_offset =
        off("LiveCatalogOffsets.SongListStateHandleOffset", LiveCatalogOffsets::kSongListStateHandleOffset);
    lc.song_list_selected_pack_offset =
        off("LiveCatalogOffsets.SongListSelectedPackOffset", LiveCatalogOffsets::kSongListSelectedPackOffset);
    lc.cell_rating_class_offset =
        off("LiveCatalogOffsets.CellRatingClassOffset", LiveCatalogOffsets::kCellRatingClassOffset);
    lc.cell_song_ptr_offset = off("LiveCatalogOffsets.CellSongPtrOffset", LiveCatalogOffsets::kCellSongPtrOffset);
    lc.cell_flag_locked_offset =
        off("LiveCatalogOffsets.CellFlagLockedOffset", LiveCatalogOffsets::kCellFlagLockedOffset);
    lc.favorite_closure_cell_offset =
        off("LiveCatalogOffsets.FavoriteClosureCellOffset", LiveCatalogOffsets::kFavoriteClosureCellOffset);

    // OnlineIsolationSignatures layout
    auto& iso = b.online_isolation;
    iso.game_manager_singleton_rva =
        rva("OnlineIsolationSignatures.GameManagerSingletonRva", OnlineIsolationSignatures::kGameManagerSingletonRva);
    iso.game_manager_score_manager_offset = off("OnlineIsolationSignatures.GameManagerScoreManagerOffset",
                                                OnlineIsolationSignatures::kGameManagerScoreManagerOffset);
    iso.score_manager_db_offset =
        off("OnlineIsolationSignatures.ScoreManagerDbOffset", OnlineIsolationSignatures::kScoreManagerDbOffset);
    iso.score_manager_scores_vec_offset = off("OnlineIsolationSignatures.ScoreManagerScoresVecOffset",
                                              OnlineIsolationSignatures::kScoreManagerScoresVecOffset);
    iso.score_manager_clears_vec_offset = off("OnlineIsolationSignatures.ScoreManagerClearsVecOffset",
                                              OnlineIsolationSignatures::kScoreManagerClearsVecOffset);
    iso.score_manager_shadow_size =
        off("OnlineIsolationSignatures.ScoreManagerShadowSize", OnlineIsolationSignatures::kScoreManagerShadowSize);
    iso.result_scene_holder_offset =
        off("OnlineIsolationSignatures.ResultSceneHolderOffset", OnlineIsolationSignatures::kResultSceneHolderOffset);
    iso.result_holder_data_offset =
        off("OnlineIsolationSignatures.ResultHolderDataOffset", OnlineIsolationSignatures::kResultHolderDataOffset);
    iso.result_data_song_id_offset =
        off("OnlineIsolationSignatures.ResultDataSongIdOffset", OnlineIsolationSignatures::kResultDataSongIdOffset);
    iso.result_data_not_saved_offset =
        off("OnlineIsolationSignatures.ResultDataNotSavedOffset", OnlineIsolationSignatures::kResultDataNotSavedOffset);
    for (size_t i = 0; i < iso.result_upload_check_return_rvas.size(); ++i) {
        const std::string key = "OnlineIsolationSignatures.ResultUploadCheckReturnRvas." + std::to_string(i);
        iso.result_upload_check_return_rvas[i] =
            rva(key, OnlineIsolationSignatures::kResultUploadCheckReturnRvas[i]);
    }

    // NativeMenuOffsets
    auto& nm = b.native_menu;
    nm.gameplay_title_return_rva =
        rva("NativeMenuOffsets.GameplayTitleReturnRva", NativeMenuOffsets::kGameplayTitleReturnRva);
    nm.gameplay_page_return_rva =
        rva("NativeMenuOffsets.GameplayPageReturnRva", NativeMenuOffsets::kGameplayPageReturnRva);
    nm.auto_cal_audio_idx_word_rva =
        rva("NativeMenuOffsets.AutoCalAudioIdxWordRva", NativeMenuOffsets::kAutoCalAudioIdxWordRva);
    nm.auto_cal_audio_idx_orig_word = NativeMenuOffsets::kAutoCalAudioIdxOrigWord;
    nm.perf_visual_idx_word_rva =
        rva("NativeMenuOffsets.PerfVisualIdxWordRva", NativeMenuOffsets::kPerfVisualIdxWordRva);
    nm.perf_visual_idx_orig_word = NativeMenuOffsets::kPerfVisualIdxOrigWord;
    nm.perf_visual_page_ptr_word_rva =
        rva("NativeMenuOffsets.PerfVisualPagePtrWordRva", NativeMenuOffsets::kPerfVisualPagePtrWordRva);
    nm.perf_visual_page_ptr_orig_word = NativeMenuOffsets::kPerfVisualPagePtrOrigWord;
    nm.pause_overlay_interactive_offset =
        off("NativeMenuOffsets.PauseOverlayInteractiveOffset", NativeMenuOffsets::kPauseOverlayInteractiveOffset);
    nm.pause_overlay_root_offset =
        off("NativeMenuOffsets.PauseOverlayRootOffset", NativeMenuOffsets::kPauseOverlayRootOffset);
    nm.pause_overlay_resume_btn_offset =
        off("NativeMenuOffsets.PauseOverlayResumeBtnOffset", NativeMenuOffsets::kPauseOverlayResumeBtnOffset);
    nm.pause_overlay_retry_btn_offset =
        off("NativeMenuOffsets.PauseOverlayRetryBtnOffset", NativeMenuOffsets::kPauseOverlayRetryBtnOffset);
    nm.pause_overlay_quit_btn_offset =
        off("NativeMenuOffsets.PauseOverlayQuitBtnOffset", NativeMenuOffsets::kPauseOverlayQuitBtnOffset);

    // HttpClientOffsets
    b.http_client.request_type_offset = off("HttpClientOffsets.RequestTypeOffset", HttpClientOffsets::kRequestTypeOffset);
    b.http_client.request_url_offset = off("HttpClientOffsets.RequestUrlOffset", HttpClientOffsets::kRequestUrlOffset);
    b.http_client.response_request_offset =
        off("HttpClientOffsets.ResponseRequestOffset", HttpClientOffsets::kResponseRequestOffset);
    b.http_client.response_succeed_offset =
        off("HttpClientOffsets.ResponseSucceedOffset", HttpClientOffsets::kResponseSucceedOffset);
    b.http_client.response_code_offset =
        off("HttpClientOffsets.ResponseCodeOffset", HttpClientOffsets::kResponseCodeOffset);

    // StorySeams + StoryVnCommandSeams + StoryProgressSignatures
    b.story.story_scene_expected_slots = slot("StorySeams.StorySceneExpectedSlots", StorySeams::kStorySceneExpectedSlots);
    b.story.story_scene_open_entry_slot = slot("StorySeams.StorySceneOpenEntrySlot", StorySeams::kStorySceneOpenEntrySlot);
    b.story.story_entry_id_offset = off("StorySeams.StoryEntryIdOffset", StorySeams::kStoryEntryIdOffset);
    b.story.vn_scene_expected_slots = slot("StorySeams.VNSceneExpectedSlots", StorySeams::kVNSceneExpectedSlots);
    b.story.vn_scene_init_with_script_slot =
        slot("StorySeams.VNSceneInitWithScriptSlot", StorySeams::kVNSceneInitWithScriptSlot);
    b.story.vn_scene_script_ptr_offset = off("StorySeams.VNSceneScriptPtrOffset", StorySeams::kVNSceneScriptPtrOffset);
    b.story.vn_scene_entry_ptr_offset = off("StorySeams.VNSceneEntryPtrOffset", StorySeams::kVNSceneEntryPtrOffset);
    b.story.vn_script_expected_slots = slot("StorySeams.VNScriptExpectedSlots", StorySeams::kVNScriptExpectedSlots);
    b.story.vn_script_load_slot = slot("StorySeams.VNScriptLoadSlot", StorySeams::kVNScriptLoadSlot);
    b.story.vn_command_expected_slots =
        slot("StoryVnCommandSeams.VnCommandExpectedSlots", StoryVnCommandSeams::kVnCommandExpectedSlots);
    b.story.vn_command_execute_slot =
        slot("StoryVnCommandSeams.VnCommandExecuteSlot", StoryVnCommandSeams::kVnCommandExecuteSlot);
    b.story.vn_say_text_offset = off("StoryVnCommandSeams.VnSayTextOffset", StoryVnCommandSeams::kVnSayTextOffset);
    b.story.vn_play_game_song_id_offset =
        off("StoryVnCommandSeams.VnPlayGameSongIdOffset", StoryVnCommandSeams::kVnPlayGameSongIdOffset);

    // PartnerAbilitySeams
    b.partner.background_char_expected_slots =
        slot("PartnerAbilitySeams.BackgroundCharExpectedSlots", PartnerAbilitySeams::kBackgroundCharExpectedSlots);
    b.partner.background_char_set_char_slot =
        slot("PartnerAbilitySeams.BackgroundCharSetCharSlot", PartnerAbilitySeams::kBackgroundCharSetCharSlot);
    b.partner.character_ability_expected_slots =
        slot("PartnerAbilitySeams.CharacterAbilityExpectedSlots", PartnerAbilitySeams::kCharacterAbilityExpectedSlots);
    b.partner.ability_get_gauge_type_slot =
        slot("PartnerAbilitySeams.AbilityGetGaugeTypeSlot", PartnerAbilitySeams::kAbilityGetGaugeTypeSlot);
    b.partner.ability_get_gauge_visual_slot =
        slot("PartnerAbilitySeams.AbilityGetGaugeVisualSlot", PartnerAbilitySeams::kAbilityGetGaugeVisualSlot);
    b.partner.ability_get_extra_lost_damage_slot =
        slot("PartnerAbilitySeams.AbilityGetExtraLostDamageSlot", PartnerAbilitySeams::kAbilityGetExtraLostDamageSlot);
    b.partner.ability_get_drain_interval_slot =
        slot("PartnerAbilitySeams.AbilityGetDrainIntervalSlot", PartnerAbilitySeams::kAbilityGetDrainIntervalSlot);

    // CourseModeSeams
    b.course_mode.course_select_expected_slots =
        slot("CourseModeSeams.CourseSelectExpectedSlots", CourseModeSeams::kCourseSelectExpectedSlots);
    b.course_mode.course_select_init_slot =
        slot("CourseModeSeams.CourseSelectInitSlot", CourseModeSeams::kCourseSelectInitSlot);
    b.course_mode.course_select_update_slot =
        slot("CourseModeSeams.CourseSelectUpdateSlot", CourseModeSeams::kCourseSelectUpdateSlot);
    b.course_mode.course_card_expected_slots =
        slot("CourseModeSeams.CourseCardExpectedSlots", CourseModeSeams::kCourseCardExpectedSlots);
    b.course_mode.course_card_init_slot =
        slot("CourseModeSeams.CourseCardInitSlot", CourseModeSeams::kCourseCardInitSlot);
    b.course_mode.course_result_expected_slots =
        slot("CourseModeSeams.CourseResultExpectedSlots", CourseModeSeams::kCourseResultExpectedSlots);
    b.course_mode.course_result_on_enter_slot =
        slot("CourseModeSeams.CourseResultOnEnterSlot", CourseModeSeams::kCourseResultOnEnterSlot);
    b.course_mode.course_result_init_slot =
        slot("CourseModeSeams.CourseResultInitSlot", CourseModeSeams::kCourseResultInitSlot);
    b.course_mode.parallel_event_expected_slots =
        slot("CourseModeSeams.ParallelEventExpectedSlots", CourseModeSeams::kParallelEventExpectedSlots);
    b.course_mode.parallel_result_expected_slots =
        slot("CourseModeSeams.ParallelResultExpectedSlots", CourseModeSeams::kParallelResultExpectedSlots);

    return b;
}

} // namespace

std::shared_ptr<const ResolvedBindings> ResolvedBindings::baseline_shared() {
    static const std::shared_ptr<const ResolvedBindings> kBaseline =
        std::make_shared<const ResolvedBindings>(build_resolved(nullptr, {}));
    return kBaseline;
}

const ResolvedBindings& ResolvedBindings::baseline() {
    return *baseline_shared();
}

std::shared_ptr<const ResolvedBindings> ResolvedBindings::from_profile(
    const core::BindingProfile* profile,
    std::string_view image_build_id) {
    if (!profile && image_build_id.empty()) return baseline_shared();
    return std::make_shared<const ResolvedBindings>(build_resolved(profile, image_build_id));
}

std::shared_ptr<const ResolvedBindings> ResolvedBindings::from_image(
    const core::IBinaryImage& image) {
    const auto profile = image.binding_profile();
    return from_profile(profile.get(), image.build_id());
}

} // namespace ark::bindings
