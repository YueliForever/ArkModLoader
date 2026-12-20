#pragma once

#include "host/owned_domain_c_abi.hpp"
#include "ark_scene_api.h"

namespace ark::runtime {

class SceneLifecycleService;
using SceneDomain = OwnedDomainApi<SceneLifecycleService, ARK_SCENE_UNAVAILABLE, ARK_SCENE_WRONG_THREAD,
                                    ARK_SCENE_UNAUTHORIZED, ARK_SCENE_DENIED>;
const ArkSceneAPI& scene_api();

} // namespace ark::runtime
