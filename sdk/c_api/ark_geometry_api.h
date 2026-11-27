#ifndef ARK_GEOMETRY_API_H
#define ARK_GEOMETRY_API_H

/* AUTO-GENERATED from sdk/idl/geometry.yaml via tools/sdk_idl.py (M8.6). */
/* Do not edit manually; update the IDL and run `python tools/sdk_idl.py`. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARK_GEOMETRY_API_MOD_ID "ark"
#define ARK_GEOMETRY_API_NAME "geometry"
#define ARK_GEOMETRY_API_VERSION 0x00010000u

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
} ArkGeometryAPI;

#ifdef __cplusplus
}
#endif

#endif /* ARK_GEOMETRY_API_H */
