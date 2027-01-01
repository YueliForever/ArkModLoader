#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "ark/core/activation.hpp"
#include "ark/core/core_facets.hpp"
#include "ark/core/hal.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark/core/native_hook_registry.hpp"
#include "ark/core/rtti_resolver.hpp"
#include "ark/core/trampoline_slot_pool.hpp"
#include "ark_gameplay_visuals_api.h"
#include "game/resolved_bindings.hpp"
#include "game/views/cocos_views.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "host/node_handle.hpp"

namespace ark::runtime {

class GameplayContext;
class IAudioPort;
class IGameplayTimingPort;
class INotePipelinePort;
class ISandboxIsolationPort;
class IUiBridgePort;

struct GameplayVisualsServiceConfig {
    GameplayContext* gameplay = nullptr;
    IGameplayTimingPort* timing = nullptr;
    IAudioPort* audio = nullptr;
    ISandboxIsolationPort* isolator = nullptr;
    INotePipelinePort* note_pipeline = nullptr;
    IUiBridgePort* cocos_bridge = nullptr;
    core::IModBusFacet* mod_bus_facet = nullptr;
    core::ILogger* logger = nullptr;
};

/**
 * Dual Perspective Camera Composition, Source-Time Snapshot & Native Visual Target Service.
 *
 * Exports `ark:gameplay_visuals` (`ArkGameplayVisualsAPI` v1.0).
 * Captures and strictly restores both ground and sky Cocos2d-x perspective cameras on lease
 * release, scene exit, sandbox leave, or mod unload. Reasserts the active pose around native
 * `CameraController::update` and `TrackLayer::visit` so native updates cannot clobber it.
 * Every write method enforces `OnlineSyncIsolator::protect_write()`.
 */
class GameplayVisualsService {
public:
    using TrackLayerVisitFn = bindings::CocosVisitFn;
    using CameraControllerUpdateFn = void (*)(void* self, float tilt_input);
    using CreatePerspectiveFn = void (*)(float fov_deg, float aspect, float z_near, float z_far, bindings::RawMat4* dst);

    struct MockTimingPoint {
        int32_t start_ms = 0;
        int32_t end_ms = 0;
        float bpm = 120.0f;
        float divisor = 4.0f;
    };

    struct MockCameraBinding {
        void* camera_controller = nullptr;
        void* ground_camera = nullptr;
        void* sky_camera = nullptr;
        void* scene = nullptr;
        uint64_t run_id = 0;
        uint64_t scene_generation = 1;
        double source_ms = 0.0;
        double chart_end_ms = 120000.0;
        float drop_rate = 5.0f;
        int32_t global_offset_ms = 0;
        float screen_width = 1920.0f;
        float screen_height = 1080.0f;
        float design_width = 1280.0f;
        float design_height = 720.0f;
        int32_t score = 0;
        int32_t combo = 0;
        int32_t max_combo = 0;
        bool mirrored = false;
        bool paused = false;
        bool finished = false;
        bool practice = false;
        bool replay = false;
        bool forced_theme = false;
        uint32_t timing_group_count = 1;
    };

    explicit GameplayVisualsService(GameplayVisualsServiceConfig config = {});
    ~GameplayVisualsService();

    GameplayVisualsService(const GameplayVisualsService&) = delete;
    GameplayVisualsService& operator=(const GameplayVisualsService&) = delete;

    void set_bindings(std::shared_ptr<const bindings::ResolvedBindings> bindings) {
        bindings_.set(std::move(bindings));
    }
    [[nodiscard]] const bindings::ResolvedBindings& resolved_bindings() const noexcept {
        return bindings_.get();
    }
    void bind_game_image(const core::IBinaryImage& image) noexcept;

    bool install_hooks(const core::RttiResolver& resolver,
                       core::NativeHookRegistry& hook_registry,
                       bool inline_hooks_available,
                       core::ILogger* logger = nullptr);
    void uninstall_hooks();
    [[nodiscard]] bool track_visit_hooked() const noexcept { return track_visit_hook_handle_ != 0; }
    [[nodiscard]] bool camera_update_hooked() const noexcept { return camera_update_hook_handle_ != 0; }

    bool export_to_mod_bus(core::ModBus& bus);
    void unexport();
    [[nodiscard]] const ArkGameplayVisualsAPI& api_table() const noexcept { return api_; }

    static GameplayVisualsService* active_instance() noexcept;

    /* Lifecycle notifications */
    void on_scene_exit(void* scene, bool destroyed = false) noexcept;
    void on_sandbox_mode_changed(ArkSandboxMode mode) noexcept;
    void mark_discontinuity() noexcept;

    /* Native hook handlers (also callable from host unit tests) */
    void on_camera_controller_update(void* camera_ctrl, float tilt_input, CameraControllerUpdateFn next) noexcept;
    void on_track_layer_visit(void* track_layer,
                              void* renderer,
                              const float* parent_transform,
                              uint32_t parent_flags,
                              uint16_t camera_mask,
                              TrackLayerVisitFn next) noexcept;

    /* C-ABI implementation methods */
    [[nodiscard]] uint32_t get_capabilities() const noexcept;
    ArkGameplayVisualsStatus get_source_time_snapshot(const ArkModContext* ctx,
                                                      ArkSourceTimeSnapshot* out_snapshot);
    ArkGameplayVisualsStatus query_timing(const ArkModContext* ctx,
                                          uint32_t timing_group_id,
                                          double time_ms,
                                          ArkTimingQueryResult* out_result);
    ArkGameplayVisualsStatus set_chart_end_time_ms(const ArkModContext* ctx, double end_ms);
    ArkGameplayVisualsStatus acquire_camera_control(const ArkModContext* ctx, uint64_t* out_lease_id);
    ArkGameplayVisualsStatus release_camera_control(const ArkModContext* ctx, uint64_t lease_id);
    ArkGameplayVisualsStatus set_camera_pose(const ArkModContext* ctx,
                                             uint64_t lease_id,
                                             const ArkCameraPose* pose) noexcept;
    ArkGameplayVisualsStatus get_camera_plane(const ArkModContext* ctx,
                                              float half_w,
                                              float half_h,
                                              ArkCameraPlane* out_plane);
    ArkGameplayVisualsStatus resolve_native_visual_target(const ArkModContext* ctx,
                                                          ArkNativeVisualTargetId target_id,
                                                          const char* target_name,
                                                          ArkNativeVisualTargetHandle* out_handle);
    ArkGameplayVisualsStatus attach_native_visual_target(const ArkModContext* ctx,
                                                         ArkNativeVisualTargetId target_id,
                                                         const char* target_name,
                                                         uint32_t attach_flags,
                                                         ArkNativeVisualTargetHandle* out_handle);
    ArkGameplayVisualsStatus apply_native_target_state(const ArkModContext* ctx,
                                                       const ArkNativeVisualTargetHandle* handle,
                                                       const ArkNativeTargetState* state);
    ArkGameplayVisualsStatus get_native_target_screen_rect(const ArkModContext* ctx,
                                                           const ArkNativeVisualTargetHandle* handle,
                                                           ArkScreenRect2D* out_rect);
    ArkGameplayVisualsStatus set_pause_menu_suspended(const ArkModContext* ctx, bool paused);
    ArkGameplayVisualsStatus reproject_track_targets(const ArkModContext* ctx);
    ArkGameplayVisualsStatus release_native_visual_targets(const ArkModContext* ctx);
    ArkGameplayVisualsStatus attach_video_background(const ArkModContext* ctx,
                                                     const char* resource_id,
                                                     int32_t offset_ms,
                                                     ArkNativeVisualTargetHandle* out_handle);
    ArkGameplayVisualsStatus sync_video_background(const ArkModContext* ctx,
                                                   const ArkNativeVisualTargetHandle* handle,
                                                   const ArkVideoBgState* state);
    ArkGameplayVisualsStatus release_video_background(const ArkModContext* ctx,
                                                      const ArkNativeVisualTargetHandle* handle);
    ArkGameplayVisualsStatus set_anomaly_policy(const ArkModContext* ctx,
                                                const char* class_pattern,
                                                ArkAnomalyControlPolicy policy);
    ArkGameplayVisualsStatus inspect_active_anomaly(const ArkModContext* ctx,
                                                    char* out_name,
                                                    size_t out_cap,
                                                    size_t* out_len);
    void unregister_mod(const char* mod_id);

    /* Backend wiring (called by GfxModule / AnomalyModule via IGameplayPort, zero cycle) */
    void bind_video_background_backend(IGameplayPort::VideoBackgroundBackend backend);
    void bind_anomaly_control_backend(IGameplayPort::AnomalyControlBackend backend);

    /* Lazy video background ready hook (replays deferred videobg state on bind) */
    void notify_video_background_ready(ArkNodeHandle video_handle);

    /* Pure perspective helper (matches Cocos2d-x Mat4::createPerspective column-major layout) */
    static void compute_perspective_mat4(float fov_deg,
                                         float aspect,
                                         float z_near,
                                         float z_far,
                                         bindings::RawMat4& out_mat) noexcept;

    /* Host unit-test injection & inspection helpers */
    void set_mock_camera_binding_for_test(std::optional<MockCameraBinding> mock);
    void set_mock_timing_groups_for_test(std::vector<std::vector<MockTimingPoint>> groups);
    void set_mock_native_targets_for_test(std::unordered_map<uint32_t, ArkNodeHandle> targets);
    [[nodiscard]] bool has_active_camera_lease() const noexcept {
        return lease_active_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool authors_pause() const noexcept { return authors_pause_; }
    [[nodiscard]] bool pause_menu_suspended() const noexcept { return pause_menu_suspended_; }
    [[nodiscard]] size_t hosted_target_count() const noexcept;
    [[nodiscard]] size_t captured_baseline_count() const noexcept;

private:
    struct CameraBaseline {
        void* camera = nullptr;
        bindings::RawVec2 pos2{};
        float pos_z = 0.0f;
        bindings::RawVec3 rot3d{};
        bindings::RawQuat quat{0.0f, 0.0f, 0.0f, 1.0f};
        float fov = 50.0f;
        float aspect = 16.0f / 9.0f;
        float near_plane = 10.0f;
        float far_plane = 10000.0f;
        bindings::RawMat4 projection{};
        uint8_t vp_dirty = 0;
        uint8_t frustum_dirty = 0;
        bool valid = false;
    };

    struct DualCameraBaseline {
        void* scene = nullptr;
        void* controller = nullptr;
        uint8_t auto_aim = 1;
        CameraBaseline ground{};
        CameraBaseline sky{};
        bool captured = false;
    };

    struct NativeBaselineState {
        ArkNodeHandle handle = kInvalidNodeHandle;
        void* raw_node = nullptr;
        bool has_pos = false;
        float pos_x = 0.0f;
        float pos_y = 0.0f;
        float pos_z = 0.0f;
        bool has_rot3d = false;
        float rot_x = 0.0f;
        float rot_y = 0.0f;
        float rot_z = 0.0f;
        bool has_scale = false;
        float scale_x = 1.0f;
        float scale_y = 1.0f;
        float scale_z = 1.0f;
        bool has_anchor = false;
        float anchor_x = 0.5f;
        float anchor_y = 0.5f;
        bool has_content_size = false;
        float content_w = 0.0f;
        float content_h = 0.0f;
        bool has_visible = false;
        bool visible = true;
        bool has_opacity = false;
        uint8_t opacity = 255u;
        bool has_color = false;
        uint8_t color_r = 255u;
        uint8_t color_g = 255u;
        uint8_t color_b = 255u;
        bool has_cascade_color = false;
        bool cascade_color = false;
        bool has_cascade_opacity = false;
        bool cascade_opacity = false;
        bool has_local_z = false;
        int32_t local_z = 0;
        bool has_global_z = false;
        float global_z = 0.0f;
        bool has_text = false;
        std::string text;
        bool has_blend = false;
        uint32_t blend_src = 0x0302u;
        uint32_t blend_dst = 0x0303u;
        std::optional<uint16_t> camera_mask;
        void* gl_program_state = nullptr;
        bool captured = false;
    };

    struct HostedNativeTarget {
        uint32_t target_id = ARK_VISUAL_TARGET_NONE;
        std::string owner_mod_id;
        ArkNodeHandle handle = kInvalidNodeHandle;
        uint64_t scene_generation = 0;
        uint32_t handle_flags = 0;
        bool owned_fallback = false;
        bool is_clone = false;
        bool deferred_video = false;
        bool is_track_target = false;
        bool baked_jacket_background = false;
        ArkNodeHandle companion = kInvalidNodeHandle;
        bool has_anchor_pos = false;
        float anchor_pos[3]{0.0f, 0.0f, 0.0f};
        bool has_authored_state = false;
        ArkNativeTargetState last_state{};
        std::string last_text_owned;
    };

    ArkNodeHandle resolve_target_handle_locked(ArkNativeVisualTargetId id,
                                               bool allow_create_fallback,
                                               std::string_view owner_mod_id,
                                               bool& out_owned_fallback);
    void capture_node_baseline_locked(ArkNodeHandle handle);
    void restore_node_baseline_locked(const NativeBaselineState& base) noexcept;
    bool apply_state_to_hosted_locked(HostedNativeTarget& entry, const ArkNativeTargetState& state);
    void reproject_track_targets_locked() noexcept;
    void release_hosted_targets_locked(std::string_view owner_filter) noexcept;
    void release_active_video_bg_locked(std::string_view owner_filter) noexcept;
    void notify_video_background_ready_locked(ArkNodeHandle video_handle);

    void init_api_table();
    ArkGameplayVisualsStatus authenticate(const ArkModContext* ctx,
                                          std::string_view& out_mod_id,
                                          core::OwnerToken& out_owner) const noexcept;
    ArkGameplayVisualsStatus enforce_offline_write(std::string_view reason,
                                                   bool hot_path,
                                                   const core::OwnerToken& owner = {}) noexcept;
    void resolve_live_cameras(void*& out_ctrl, void*& out_ground, void*& out_sky) const noexcept;
    void capture_single_camera(void* camera, CameraBaseline& out) const noexcept;
    void restore_single_camera(const CameraBaseline& base) const noexcept;
    void capture_dual_baseline_locked() noexcept;
    void restore_dual_baseline_locked(bool scene_alive = true) noexcept;
    void apply_cached_pose_to_cameras() noexcept;
    void apply_pose_to_single_camera(void* camera,
                                     const CameraBaseline& base,
                                     const ArkCameraPose& pose,
                                     bool is_sky) const noexcept;
    void create_perspective(float fov_deg,
                            float aspect,
                            float z_near,
                            float z_far,
                            bindings::RawMat4& out_mat) const noexcept;
    [[nodiscard]] void* current_scene_ptr() const noexcept;
    [[nodiscard]] uint64_t current_run_id() const noexcept;

    GameplayVisualsServiceConfig cfg_;
    bindings::BindingsHolder bindings_{};
    CreatePerspectiveFn native_create_perspective_ = nullptr;
    void (*retain_ref_)(void*) = nullptr;
    void (*release_ref_)(void*) = nullptr;
    core::ModBus* bus_ = nullptr;
    bool exported_ = false;
    ArkGameplayVisualsAPI api_{};

    core::NativeHookRegistry* hook_registry_ = nullptr;
    uint64_t track_visit_hook_handle_ = 0;
    uint64_t camera_update_hook_handle_ = 0;

    mutable std::mutex control_mutex_;
    core::ResourceDomain ownership_;
    std::atomic<bool> lease_active_{false};
    std::atomic<bool> pose_active_{false};
    uint64_t active_lease_id_ = 0;
    uint64_t next_lease_id_ = 1;
    std::string lease_owner_mod_;
    core::OwnerToken lease_owner_token_;
    bool write_latched_ = false;
    uint64_t write_latched_run_id_ = 0;
    core::OwnerToken write_latched_owner_;

    DualCameraBaseline baseline_{};
    ArkCameraPose cached_pose_{};

    /* Source-time discontinuity detection */
    std::atomic<bool> discontinuity_pending_{false};
    bool has_last_source_ms_ = false;
    double last_source_ms_ = 0.0;
    uint64_t last_scene_gen_ = 0;

    /* Native target baseline hosting (P3-2) */
    std::unordered_map<uint64_t, NativeBaselineState> captured_baselines_;
    std::vector<uint64_t> baseline_capture_order_;
    std::vector<HostedNativeTarget> hosted_targets_;
    bool authors_pause_ = false;
    bool pause_menu_suspended_ = false;
    std::unordered_map<uint32_t, ArkNodeHandle> mock_native_targets_;

    /* Decoupled video background & anomaly control backends (P4-3) */
    IGameplayPort::VideoBackgroundBackend video_bg_backend_{};
    IGameplayPort::AnomalyControlBackend anomaly_backend_{};
    ArkNodeHandle active_video_bg_handle_ = kInvalidNodeHandle;
    std::string active_video_bg_owner_;
    std::vector<std::string> anomaly_policy_owners_;

    /* Optional host test mocks */
    std::optional<MockCameraBinding> mock_binding_;
    std::vector<std::vector<MockTimingPoint>> mock_timing_groups_;

    GameplayVisualsService* prev_active_instance_ = nullptr;
};

} // namespace ark::runtime
