#pragma once

#include <string>

#include "ark/core/hal.hpp"
#include "ark/core/vfs.hpp"
#include "platform_bridge/platform_bridge_service.hpp"

namespace ark::ios {

void bind_ios_platform_bridge(runtime::PlatformBridgeService& bridge,
                              const std::string& staging_root,
                              core::ILogger* logger);

core::VfsApkAssetLister make_ios_bundle_asset_lister();

} // namespace ark::ios
