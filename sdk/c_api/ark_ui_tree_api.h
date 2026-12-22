#ifndef ARK_UI_TREE_API_H
#define ARK_UI_TREE_API_H

/* AUTO-GENERATED from sdk/idl/ui_tree.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_UI_TREE_API_MOD_ID "ark"
#define ARK_UI_TREE_API_NAME "ui_tree"
#define ARK_UI_TREE_API_VERSION 0x00010008u

typedef bool (*ArkNodeFieldConstruct)(void* storage, void* context);
typedef void (*ArkNodeFieldDestroy)(void* storage);

typedef struct ArkUiVisibleRect {
    float origin_x;
    float origin_y;
    float width;
    float height;
} ArkUiVisibleRect;

typedef struct ArkUiNodeInfo {
    void* node_ptr;
    void* parent_ptr;
    char rtti_class[128];
    char name[128];
    int32_t tag;
    int32_t local_z;
    uint32_t child_count;
    float x;
    float y;
    float z;
    float scale_x;
    float scale_y;
    float scale_z;
    float rotation;
    float skew_x;
    float skew_y;
    float anchor_x;
    float anchor_y;
    float width;
    float height;
    uint8_t opacity;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t visible;
    uint8_t is_widget;
    uint8_t is_layout;
    uint8_t touch_enabled;
} ArkUiNodeInfo;

typedef void (*ArkCsbLoadCallback)(const char* csb_path, void* root_node, void* user_data);
typedef void (*ArkUiButtonClickFn)(void* user_data);
typedef void (*ArkTweenCompleteFn)(void* user_data);

typedef struct ArkTweenHandleSpec {
    uint64_t node_handle;
    uint32_t prop;
    uint32_t ease;
    float from_x;
    float from_y;
    float to_x;
    float to_y;
    float duration_sec;
    float delay_sec;
    int32_t repeat_count;
    uint8_t ping_pong;
    uint8_t has_from;
    uint8_t reserved[2];
    ArkTweenCompleteFn on_complete;
    void* user_data;
} ArkTweenHandleSpec;

typedef struct ArkAxisLayoutSpec {
    uint32_t struct_size;
    uint8_t axis;
    uint8_t main_align;
    uint8_t cross_align;
    uint8_t flags;
    float gap;
    float padding_left;
    float padding_right;
    float padding_top;
    float padding_bottom;
    float max_main_extent;
    float default_child_w;
    float default_child_h;
} ArkAxisLayoutSpec;

typedef struct ArkAnchorLayoutSpec {
    uint32_t struct_size;
    uint8_t default_anchor;
    uint8_t flags;
    uint8_t reserved[2];
    float margin_top;
    float margin_bottom;
    float margin_left;
    float margin_right;
} ArkAnchorLayoutSpec;

typedef struct ArkUiTextureMemoryStats {
    uint64_t total_bytes;
    uint64_t budget_bytes;
    uint32_t texture_count;
    uint32_t atlas_count;
    uint32_t active_ref_textures;
    uint32_t evictions;
    uint32_t gc_runs;
    uint32_t reserved;
} ArkUiTextureMemoryStats;

typedef struct ArkUiDesignRect {
    float cx;
    float cy;
    float width;
    float height;
} ArkUiDesignRect;

typedef void (*ArkUiButtonPressFn)(bool pressed, void* user_data);
typedef bool (*ArkUiTouchDragFn)(int32_t phase, float x, float y, float dx, float dy, void* user_data);
typedef bool (*ArkUiButtonRedirectFn)(uint64_t button_handle, void* user_data);

typedef struct ArkUiTreeAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*is_ready)(void);
    bool (*is_csb_hook_installed)(void);
    void* (*get_running_scene)(void);
    bool (*inspect_node)(void* cocos_node, ArkUiNodeInfo* out_info);
    void* (*find_by_path)(void* root_node, const char* path_expr);
    void* (*find_by_tag)(void* root_node, int32_t tag, int32_t max_depth);
    void* (*find_by_rtti)(void* root_node, const char* rtti_substr, int32_t max_depth);
    bool (*reparent_node)(void* cocos_node, void* new_parent, int32_t z_order);
    void* (*clone_widget)(void* cocos_widget);
    bool (*set_name)(void* cocos_node, const char* name);
    bool (*set_tag)(void* cocos_node, int32_t tag);
    bool (*set_skew)(void* cocos_node, float skew_x, float skew_y);
    bool (*set_widget_enabled)(void* cocos_widget, bool enabled);
    bool (*set_widget_touch_enabled)(void* cocos_widget, bool enabled);
    bool (*set_layout_clipping)(void* cocos_layout, bool enabled);
    void* (*create_node)(void);
    void* (*create_layout)(float width, float height, bool clipping);
    void* (*create_clipping_node)(void* stencil_node);
    void* (*create_scale9_sprite)(void);
    uint64_t (*register_csb_callback)(const char* mod_id, const char* path_pattern, int32_t priority, ArkCsbLoadCallback cb, void* user_data);
    bool (*unregister_csb_callback)(const char* mod_id, uint64_t handle);
    void (*unregister_mod)(const char* mod_id);
    bool (*get_visible_rect)(ArkUiVisibleRect* out_rect);
    bool (*is_handle_valid)(uint64_t node_handle);
    uint64_t (*create_draw_node)(const char* mod_id, uint64_t parent_handle, int32_t z_order);
    bool (*draw_solid_rect)(uint64_t draw_node_handle, float x, float y, float w, float h, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
    bool (*draw_rect)(uint64_t draw_node_handle, float x, float y, float w, float h, float border_width, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
    uint64_t (*create_label)(const char* mod_id, uint64_t parent_handle, const char* text, float font_scale, int32_t z_order);
    bool (*set_handle_position)(uint64_t node_handle, float x, float y);
    bool (*set_handle_text)(uint64_t label_handle, const char* text);
    bool (*remove_handle_node)(uint64_t node_handle);
    uint64_t (*create_container_handle)(const char* mod_id, uint64_t parent_handle, int32_t z_order);
    uint64_t (*create_sprite_handle)(const char* mod_id, uint64_t parent_handle, const char* texture_path, int32_t z_order);
    uint64_t (*create_native_button_handle)(const char* mod_id, uint64_t parent_handle, const char* normal_tex, const char* pressed_tex, int32_t z_order, ArkUiButtonClickFn on_click, void* user_data);
    bool (*draw_line)(uint64_t draw_node_handle, float x1, float y1, float x2, float y2, float thickness, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
    bool (*set_handle_scale)(uint64_t node_handle, float sx, float sy);
    bool (*set_handle_rotation)(uint64_t node_handle, float degrees);
    bool (*set_handle_anchor)(uint64_t node_handle, float ax, float ay);
    bool (*set_handle_opacity)(uint64_t node_handle, uint8_t opacity);
    bool (*set_handle_visible)(uint64_t node_handle, bool visible);
    bool (*is_handle_visible)(uint64_t node_handle, bool* out_visible);
    bool (*set_handle_skew)(uint64_t node_handle, float skew_x, float skew_y);
    bool (*set_handle_sprite_texture)(uint64_t node_handle, const char* texture_path);
    bool (*size_handle_sprite)(uint64_t node_handle, float width, float height);
    bool (*set_handle_transform_3d)(uint64_t node_handle, uint32_t transform_kind, float x, float y, float z);
    size_t (*get_handle_children)(uint64_t parent_handle, uint64_t* out_handles, size_t capacity);
    void* (*raw_node_of)(uint64_t node_handle);
    void* (*owner_scene_of)(uint64_t node_handle);
    uint64_t (*wrap_mod_node)(const char* mod_id, void* native_ptr, void* owner_scene, uint64_t parent_handle);
    uint64_t (*wrap_borrowed_node)(void* native_ptr, void* owner_scene);
    bool (*add_child_raw)(void* parent_ptr, void* child_ptr, int32_t z_order);
    uint64_t (*start_tween)(const ArkTweenHandleSpec* spec);
    bool (*cancel_tween)(uint64_t tween_handle);
    uint64_t (*fx_fade)(uint64_t node_handle, uint8_t from_alpha, uint8_t to_alpha, float duration_sec, uint32_t ease);
    uint64_t (*fx_move)(uint64_t node_handle, float target_x, float target_y, float duration_sec, uint32_t ease);
    uint64_t (*get_by_id)(const char* node_id, uint64_t root_handle);
    bool (*set_node_id)(uint64_t node_handle, const char* node_id);
    size_t (*get_node_id)(uint64_t node_handle, char* out_buf, size_t out_cap);
    bool (*set_axis_layout)(uint64_t container_handle, const ArkAxisLayoutSpec* spec);
    bool (*set_anchor_layout)(uint64_t container_handle, const ArkAnchorLayoutSpec* spec);
    bool (*set_anchor_layout_child)(uint64_t container_handle, uint64_t child_handle, uint8_t anchor, float offset_x, float offset_y);
    bool (*clear_layout)(uint64_t container_handle);
    bool (*update_layout)(uint64_t container_handle);
    void* (*get_or_create_field_blob)(uint64_t node, const char* owner_mod_id, const char* key, size_t size, size_t alignment, ArkNodeFieldConstruct construct, ArkNodeFieldDestroy destroy, void* context);
    bool (*erase_field_blob)(uint64_t node, const char* owner_mod_id, const char* key);
    bool (*get_handle_text)(uint64_t label_handle, char* out_buf, size_t out_cap, size_t* out_len);
    uint64_t (*find_child_recursive_handle)(uint64_t parent_handle, const char* name, int32_t max_depth);
    bool (*get_texture_memory_stats)(const char* mod_id_or_null, ArkUiTextureMemoryStats* out_stats);
    bool (*set_texture_memory_budget)(uint64_t budget_bytes);
    uint32_t (*purge_unused_textures)(void);
    uint64_t (*register_touch_button)(const char* mod_id, void* owner_scene, uint64_t visual_handle, const ArkUiDesignRect* fallback_rect, bool modal_only, ArkUiButtonClickFn on_click, ArkUiButtonPressFn on_press, void* user_data);
    bool (*unregister_touch_button)(uint64_t button_id);
    uint64_t (*register_drag_rect)(const char* mod_id, void* owner_scene, uint64_t bounds_handle, const ArkUiDesignRect* fallback_rect, bool modal_only, ArkUiTouchDragFn on_drag, void* user_data);
    bool (*unregister_drag_rect)(uint64_t drag_id);
    bool (*push_modal)(const char* modal_id, void* owner_scene, const char* owner_mod_id);
    bool (*pop_modal)(const char* modal_id);
    bool (*set_game_input_blocked)(const char* mod_id, bool blocked, bool allow_ui_overlays);
    uint64_t (*create_touch_region)(const char* mod_id, uint64_t anchor, const ArkUiDesignRect* normalized, ArkUiButtonClickFn on_click, void* user_data);
    uint64_t (*register_button_redirect)(const char* mod_id, uint64_t button_handle, int32_t priority, ArkUiButtonRedirectFn on_click, void* user_data);
    bool (*unregister_button_redirect)(const char* mod_id, uint64_t redirect_id);
} ArkUiTreeAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_UI_TREE_API_H */
