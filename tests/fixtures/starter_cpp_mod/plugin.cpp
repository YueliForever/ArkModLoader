#include "ark_sdk.hpp"

namespace {

constexpr ArkModMetadata kMetadata{
    "example.starter_cpp", "C++ Starter", "0.1.0", ARK_CAP_NONE, 0,
};
ark::sdk::HostClient sdk;
ark::sdk::ScopedSceneEnterSub scene_subscription;

void on_scene_enter(const ArkSceneEventInfo* event, void*) {
    if (event && event->scene_name) {
        sdk.log(ARK_LOG_INFO, kMetadata.id, event->scene_name);
    }
}

} // namespace

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version() {
    return ARK_API_MAKE_VERSION(2u, 0u);
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx, const ArkHostAPI* host,
                                        const ArkModMetadata** metadata) {
    if (!metadata || !sdk.bind(ctx, host)) return false;

    scene_subscription = sdk.on_scene_enter(on_scene_enter, nullptr);
    if (!scene_subscription) {
        sdk.reset();
        return false;
    }

    *metadata = &kMetadata;
    sdk.log(ARK_LOG_INFO, kMetadata.id, "C++ starter loaded");
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown() {
    scene_subscription.reset();
    sdk.reset();
}
