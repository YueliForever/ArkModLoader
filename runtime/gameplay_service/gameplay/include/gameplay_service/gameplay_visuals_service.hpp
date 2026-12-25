#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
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
    using TrackLayerVisitFn = void (*)(void* self, void* renderer, const float* parent_transform, uint32_t parent_flags);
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
    void on_scene_exit(void* scene) noexcept;
    void on_sandbox_mode_changed(ArkSandboxMode mode) noexcept;
    void mark_discontinuity() noexcept;

    /* Native hook handlers (also callable from host unit tests) */
    void on_camera_controller_update(void* camera_ctrl, float tilt_input, CameraControllerUpdateFn next) noexcept;
    void on_track_layer_visit(void* track_layer,
                              void* renderer,
                              const float* parent_transform,
                              uint32_t parent_flags,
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
    void unregister_mod(const char* mod_id);

    /* Pure perspective helper (matches Cocos2d-x Mat4::createPerspective column-major layout) */
    static void compute_perspective_mat4(float fov_deg,
                                         float aspect,
                                         float z_near,
                                         float z_far,
                                         bindings::RawMat4& out_mat) noexcept;

    /* Host unit-test injection helpers */
    void set_mock_camera_binding_for_test(std::optional<MockCameraBinding> mock);
    void set_mock_timing_groups_for_test(std::vector<std::vector<MockTimingPoint>> groups);
    [[nodiscard]] bool has_active_camera_lease() const noexcept {
        return lease_active_.load(std::memory_order_acquire);
    }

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
        void* controller = nullptr;
        uint8_t auto_aim = 1;
        CameraBaseline ground{};
        CameraBaseline sky{};
        bool captured = false;
    };

    void init_api_table();
    ArkGameplayVisualsStatus authenticate(const ArkModContext* ctx,
                                          std::string_view& out_mod_id,
                                          core::OwnerToken& out_owner) const noexcept;
    ArkGameplayVisualsStatus enforce_offline_write(std::string_view reason, bool hot_path) noexcept;
    void resolve_live_cameras(void*& out_ctrl, void*& out_ground, void*& out_sky) const noexcept;
    void capture_single_camera(void* camera, CameraBaseline& out) const noexcept;
    void restore_single_camera(const CameraBaseline& base) const noexcept;
    void capture_dual_baseline_locked() noexcept;
    void restore_dual_baseline_locked() noexcept;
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

    DualCameraBaseline baseline_{};
    ArkCameraPose cached_pose_{};

    /* Source-time discontinuity detection */
    std::atomic<bool> discontinuity_pending_{false};
    bool has_last_source_ms_ = false;
    double last_source_ms_ = 0.0;
    uint64_t last_scene_gen_ = 0;

    /* Optional host test mocks */
    std::optional<MockCameraBinding> mock_binding_;
    std::vector<std::vector<MockTimingPoint>> mock_timing_groups_;

    GameplayVisualsService* prev_active_instance_ = nullptr;
};

} // namespace ark::runtime
