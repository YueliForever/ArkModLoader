#pragma once

#include <jni.h>

#include <string>

namespace ark::core {
class ILogger;
} // namespace ark::core

namespace ark::runtime {
class PlatformBridgeService;
} // namespace ark::runtime

namespace ark::android {

void try_bind_platform_bridge_jni(JavaVM* vm,
                                  runtime::PlatformBridgeService& bridge,
                                  std::string staging_root,
                                  core::ILogger* logger);
void init_platform_bridge_activity(JavaVM* vm);

} // namespace ark::android
