#ifndef ARK_GEOMETRY_API_H
#define ARK_GEOMETRY_API_H

/* AUTO-GENERATED from sdk/idl/geometry.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ark_api.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_GEOMETRY_API_MOD_ID "ark"
#define ARK_GEOMETRY_API_NAME "geometry"
#define ARK_GEOMETRY_API_VERSION 0x00010001u
#define ARK_FRAME_GEOMETRY_FLAG_CAMERA_VALID 0x01u
#define ARK_FRAME_GEOMETRY_FLAG_INV_VP_VALID 0x02u
#define ARK_FRAME_GEOMETRY_FLAG_MIRRORED 0x04u
#define ARK_FRAME_GEOMETRY_FLAG_CUSTOM_MIRROR 0x08u
#define ARK_FRAME_GEOMETRY_FLAG_FLIPPED_SKY_PLANE 0x10u
#define ARK_GEOMETRY_BATCH_MAX_POINTS 16384u

typedef struct ArkVec3 {
    float x;
    float y;
    float z;
} ArkVec3;

typedef struct ArkProjectedPoint {
    float x;
    float y;
    float ndc_z;
    float clip_w;
    uint8_t visible;
    uint8_t reserved[3];
} ArkProjectedPoint;

typedef struct ArkWorldRay {
    ArkVec3 origin;
    ArkVec3 direction;
} ArkWorldRay;

typedef enum ArkNodeTransform3D {
    ARK_NODE_POSITION_3D = 0,
    ARK_NODE_ROTATION_3D = 1,
    ARK_NODE_SCALE_3D = 2
} ArkNodeTransform3D;

typedef struct ArkTrackLaneSpec {
    ArkVec3 origin;
    float width;
    float tilt_deg;
    float min_z;
    float max_z;
} ArkTrackLaneSpec;

#define ARK_TRACK_MESH_MAX_VERTICES 65535u
#define ARK_TRACK_MESH_3D_MAX_VERTICES 65535u

typedef struct ArkTrackMeshVertex {
    float lane_x;
    float lane_z;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} ArkTrackMeshVertex;

typedef struct ArkTrackMesh3DVertex {
    float x;
    float y;
    float z;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} ArkTrackMesh3DVertex;

typedef struct ArkTrackLaneHit {
    uint64_t lane;
    ArkVec3 world;
    float lane_x;
    float lane_z;
    float distance;
} ArkTrackLaneHit;

typedef enum ArkTrackTouchPhase {
    ARK_TRACK_TOUCH_BEGIN = 0,
    ARK_TRACK_TOUCH_MOVE = 1,
    ARK_TRACK_TOUCH_END = 2
} ArkTrackTouchPhase;

typedef struct ArkTrackTouch {
    uint64_t sequence;
    int64_t touch_id;
    ArkTrackTouchPhase phase;
    float x;
    float y;
    ArkTrackLaneHit hit;
} ArkTrackTouch;

typedef enum ArkCustomNoteCarrier {
    ARK_NOTE_CARRIER_TAP = 0,
    ARK_NOTE_CARRIER_HOLD = 1,
    ARK_NOTE_CARRIER_ARC = 2,
    ARK_NOTE_CARRIER_ARCTAP = 3
} ArkCustomNoteCarrier;

typedef struct ArkNoteHitboxSpec {
    uint8_t plane;
    uint8_t valid;
    uint16_t reserved;
    float min_x;
    float max_x;
    float min_v;
    float max_v;
    float depth;
} ArkNoteHitboxSpec;

typedef struct ArkCustomAffParseInput {
    const char* keyword;
    const char* const* args;
    size_t arg_count;
    int32_t line_number;
    int32_t default_time_ms;
} ArkCustomAffParseInput;

typedef struct ArkCustomAffParseOutput {
    int32_t time_ms;
    int32_t end_ms;
    int32_t carrier_lane;
    float x;
    float y;
    float x_end;
    float y_end;
    uint8_t has_x_end;
    uint8_t has_y_end;
    uint16_t reserved;
    ArkNoteHitboxSpec hitbox;
    char track_lane_id[128];
} ArkCustomAffParseOutput;

typedef struct ArkNoteRenderContext {
    int32_t time_ms;
    uint8_t kind;
    uint8_t flipped_sky;
    uint8_t hidden;
    uint8_t reserved;
    const char* custom_type;
    const char* track_lane_id;
    int32_t note_time_ms;
    int32_t note_end_ms;
    float pos_x;
    float pos_y;
    float pos_z;
    float offset_x;
    float offset_y;
    float offset_z;
    float rot_x;
    float rot_y;
    float rot_z;
    float scale_x;
    float scale_y;
    float scale_z;
    float alpha;
} ArkNoteRenderContext;

typedef struct ArkNoteJudgeContext {
    int32_t note_time_ms;
    int32_t note_end_ms;
    int32_t hit_time_ms;
    int32_t delta_ms;
    uint8_t kind;
    uint8_t reserved[3];
    uint64_t track_lane_handle;
    const char* custom_type;
    const char* track_lane_id;
    ArkVec3 hit_world;
} ArkNoteJudgeContext;

typedef struct ArkNoteJudgeDecision {
    int32_t judge_type;
    int32_t early_late;
    uint8_t consume_touch;
    uint8_t reserved[3];
} ArkNoteJudgeDecision;

typedef bool (*ArkCustomAffParseFn)(const ArkCustomAffParseInput* in, ArkCustomAffParseOutput* out, void* user_data);
typedef void (*ArkNoteRenderTransformFn)(ArkNoteRenderContext* ctx, void* user_data);
typedef bool (*ArkNoteCustomJudgeFn)(const ArkNoteJudgeContext* ctx, ArkNoteJudgeDecision* out_decision, void* user_data);

typedef struct ArkCustomNoteTypeDesc {
    const char* id;
    const char* aff_keyword;
    ArkCustomNoteCarrier carrier;
    int32_t early_ms;
    int32_t late_ms;
    ArkCustomAffParseFn parse;
    ArkNoteRenderTransformFn render;
    ArkNoteCustomJudgeFn judge;
    void* user_data;
} ArkCustomNoteTypeDesc;

typedef enum ArkGeometryStatus {
    ARK_GEOMETRY_OK = 0,
    ARK_GEOMETRY_INVALID_ARGUMENT = 1,
    ARK_GEOMETRY_UNAVAILABLE = 2,
    ARK_GEOMETRY_WRONG_THREAD = 3,
    ARK_GEOMETRY_UNAUTHORIZED = 4,
    ARK_GEOMETRY_NOT_INVERTIBLE = 5,
    ARK_GEOMETRY_STALE_GENERATION = 6,
    ARK_GEOMETRY_NOT_FOUND = 7,
    ARK_GEOMETRY_BUSY = 8,
    ARK_GEOMETRY_BUDGET_EXCEEDED = 9
} ArkGeometryStatus;

typedef enum ArkCoordOrigin {
    ARK_COORD_ORIGIN_BOTTOM_LEFT = 0,
    ARK_COORD_ORIGIN_TOP_LEFT = 1
} ArkCoordOrigin;

typedef enum ArkCoordUnits {
    ARK_COORD_UNITS_DESIGN_POINTS = 0,
    ARK_COORD_UNITS_SURFACE_PIXELS = 1,
    ARK_COORD_UNITS_NORMALIZED = 2
} ArkCoordUnits;

typedef enum ArkHandedness {
    ARK_HANDEDNESS_RIGHT = 0,
    ARK_HANDEDNESS_LEFT = 1
} ArkHandedness;

typedef enum ArkMatrixOrder {
    ARK_MATRIX_COLUMN_MAJOR = 0,
    ARK_MATRIX_ROW_MAJOR = 1
} ArkMatrixOrder;

typedef enum ArkClipSpace {
    ARK_CLIP_SPACE_OPENGL_NEG1_TO_1 = 0,
    ARK_CLIP_SPACE_ZERO_TO_ONE_Z = 1
} ArkClipSpace;

typedef enum ArkTransformDirection {
    ARK_TRANSFORM_WORLD_TO_CLIP = 0
} ArkTransformDirection;

typedef struct ArkViewportRect {
    float x;
    float y;
    float width;
    float height;
} ArkViewportRect;

typedef struct ArkGeometrySafeArea {
    float top;
    float bottom;
    float left;
    float right;
} ArkGeometrySafeArea;

typedef struct ArkScreenPoint {
    float x;
    float y;
} ArkScreenPoint;

typedef struct ArkFrameGeometry {
    uint32_t struct_size;
    uint32_t flags;
    uint64_t frame_id;
    uint64_t run_id;
    uint64_t scene_generation;
    uint64_t viewport_generation;
    uint64_t geometry_revision;
    uint64_t timing_group_transform_version;
    float design_width;
    float design_height;
    float surface_width;
    float surface_height;
    ArkViewportRect viewport;
    ArkViewportRect visible_rect;
    ArkGeometrySafeArea safe_area_insets;
    ArkGeometrySafeArea safe_area_norm;
    float glview_scale_x;
    float glview_scale_y;
    float pixel_ratio;
    int32_t resolution_policy;
    uint8_t coord_origin;
    uint8_t coord_units;
    uint8_t handedness;
    uint8_t matrix_order;
    uint8_t clip_space;
    uint8_t transform_direction;
    uint16_t track_camera_mask;
    float cam_z;
    float cam_scale;
    float z_reference;
    uint32_t reserved;
    float view_proj[16];
    float inv_view_proj[16];
} ArkFrameGeometry;

typedef void (*ArkViewportChangedFn)(const ArkFrameGeometry* snapshot, uint64_t previous_viewport_generation, void* user_data);

typedef struct ArkGeometryAPI {
    uint32_t api_version;
    uint32_t struct_size;

    bool (*project_world_to_screen)(const ArkVec3* world, ArkProjectedPoint* out_point);
    bool (*unproject_screen_ray)(float x, float y, ArkWorldRay* out_ray);
    uint64_t (*get_gameplay_track_node)(void);
    bool (*set_node_transform_3d)(uint64_t node, ArkNodeTransform3D transform, const ArkVec3* value);
    uint64_t (*register_track_lane)(uint64_t track, const char* mod_id, const char* lane_id, const ArkTrackLaneSpec* spec);
    bool (*unregister_track_lane)(const char* mod_id, uint64_t lane);
    bool (*pick_track_lane)(float x, float y, ArkTrackLaneHit* out_hit);
    bool (*get_track_lane_quad)(uint64_t lane, ArkVec3 out_corners[4]);
    size_t (*read_track_touches)(uint64_t after, ArkTrackTouch* out, size_t capacity);
    bool (*set_track_lane_mesh)(const char* mod_id, uint64_t lane, const ArkTrackMeshVertex* vertices, size_t count);
    bool (*register_custom_note_type)(const char* mod_id, const ArkCustomNoteTypeDesc* desc);
    void (*unregister_mod_note_types)(const char* mod_id);
    bool (*apply_chart_aff)(const char* aff_text);
    uint64_t (*register_track_mesh_3d)(uint64_t track, const char* mod_id, const char* mesh_id);
    bool (*set_track_mesh_3d)(const char* mod_id, uint64_t mesh, const ArkTrackMesh3DVertex* vertices, size_t count);
    bool (*unregister_track_mesh_3d)(const char* mod_id, uint64_t mesh);
    int32_t (*get_frame_geometry)(const ArkModContext* ctx, ArkFrameGeometry* out_geometry);
    int32_t (*project_batch)(const ArkModContext* ctx, uint64_t expected_scene_generation, const ArkVec3* world_points, size_t count, ArkProjectedPoint* out_points, size_t* out_written);
    int32_t (*unproject_batch)(const ArkModContext* ctx, uint64_t expected_scene_generation, const ArkScreenPoint* screen_points, size_t count, ArkWorldRay* out_rays, size_t* out_written);
    int32_t (*subscribe_viewport_changed)(const ArkModContext* ctx, ArkViewportChangedFn callback, void* user_data, uint64_t* out_token);
    int32_t (*unsubscribe_viewport_changed)(const ArkModContext* ctx, uint64_t token);
} ArkGeometryAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_GEOMETRY_API_H */
