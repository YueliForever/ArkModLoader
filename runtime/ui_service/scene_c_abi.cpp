#include "ui_service/scene_c_abi.hpp"
#include "ui_service/scene_lifecycle_service.hpp"
#include "host/generated/ark_scene_api.generated.hpp"

namespace ark::runtime {
namespace {

ArkSceneSnapshot project(const SceneSnapshot& v) {
    ArkSceneSnapshot out{};
    out.struct_size = sizeof(out);
    out.sequence = v.sequence;
    out.generation = v.scene_generation;
    out.top_generation = v.top_generation;
    out.main_root = v.main;
    out.top_root = v.top;
    out.transition_id = v.transition.id;
    out.from_root = v.transition.from;
    out.to_root = v.transition.to;
    out.phase = static_cast<uint32_t>(v.phase);
    out.transition_state = static_cast<uint32_t>(v.transition.state);
    out.blocked = static_cast<uint32_t>(v.blocked);
    out.ready = v.ready();
    out.interactive = v.interactive;
    out.paused = v.paused;
    copy_api_string(out.name, v.name);
    copy_api_string(out.top_name, v.top_name);
    return out;
}

template<SceneSignal Signal>
int32_t subscribe(const ArkModContext* ctx, ArkSceneObserver cb, void* data, uint64_t* token) {
    return SceneDomain::call(ctx, [&](auto& service) {
        if (!cb || !token) return ARK_SCENE_INVALID_ARGUMENT;
        *token = service.subscribe_scene(Signal, [cb, data](const SceneSnapshot& view) {
            auto copy = project(view);
            cb(&copy, data);
        });
        return *token ? ARK_SCENE_OK : ARK_SCENE_BUSY;
    });
}

} // namespace

const ArkSceneAPI& scene_api() {
    using Api = SceneDomain;
    static const auto table = idl::make_ArkSceneAPI(
        [](const ArkModContext* ctx, ArkSceneSnapshot* out) {
            return Api::call(ctx, [&](auto& service) {
                if (!out || out->struct_size < sizeof(*out)) return ARK_SCENE_INVALID_ARGUMENT;
                *out = project(service.scene_snapshot());
                return ARK_SCENE_OK;
            });
        },
        [](const ArkModContext* ctx, bool* out) {
            return Api::call(ctx, [&](auto& service) {
                if (!out) return ARK_SCENE_INVALID_ARGUMENT;
                *out = service.scene_snapshot().ready();
                return ARK_SCENE_OK;
            });
        },
        [](const ArkModContext* ctx, bool* out) {
            return Api::call(ctx, [&](auto& service) {
                if (!out) return ARK_SCENE_INVALID_ARGUMENT;
                *out = service.scene_snapshot().interactive;
                return ARK_SCENE_OK;
            });
        },
        subscribe<SceneSignal::Ready>, subscribe<SceneSignal::Begin>, subscribe<SceneSignal::End>,
        [](const ArkModContext* ctx, uint64_t root, uint64_t* generation) {
            return Api::call(ctx, [&](auto& service) {
                if (!generation) return ARK_SCENE_INVALID_ARGUMENT;
                *generation = service.generation_of(root);
                return *generation ? ARK_SCENE_OK : ARK_SCENE_NOT_FOUND;
            });
        },
        subscribe<SceneSignal::Interactivity>,
        [](const ArkModContext* ctx, uint64_t token) {
            return Api::call(ctx, [&](auto& service) {
                return service.unsubscribe_scene(token) ? ARK_SCENE_OK : ARK_SCENE_NOT_FOUND;
            });
        },
        [](const ArkModContext* ctx, const char* slot, ArkSceneMount* out) {
            return Api::call(ctx, [&](auto& service) {
                if (!slot || !out || out->struct_size < sizeof(*out)) return ARK_SCENE_INVALID_ARGUMENT;
                auto m = service.resolve_mount(slot);
                *out = {sizeof(*out), m.token, m.root, m.generation};
                return m.token ? ARK_SCENE_OK : ARK_SCENE_UNSUPPORTED;
            }, ARK_CAP_HUD_OVERLAY);
        },
        [](const ArkModContext* ctx, uint64_t token) {
            return Api::call(ctx, [&](auto& service) {
                return service.release_mount(token) ? ARK_SCENE_OK : ARK_SCENE_NOT_FOUND;
            });
        },
        subscribe<SceneSignal::MountLost>);
    return table;
}

} // namespace ark::runtime
