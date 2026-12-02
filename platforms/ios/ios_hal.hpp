#pragma once

#include <memory>
#include <string>

#include "ark/core/hal.hpp"
#include "ark/core/ios_static_bridge.hpp"

namespace ark::ios {

std::shared_ptr<core::StaticBridgeTable> discover_ios_static_bridge();
std::unique_ptr<core::IBinaryImage> create_macho_binary_image(
    std::shared_ptr<core::StaticBridgeTable> static_bridge = nullptr);
std::unique_ptr<core::IHookBackend> create_ios_hook_backend(
    std::shared_ptr<core::StaticBridgeTable> static_bridge = nullptr);
std::unique_ptr<core::ILogger> create_ios_logger(const std::string& logs_dir);
std::unique_ptr<core::IStorageProvider> create_ios_storage(const std::string& base_dir);

} // namespace ark::ios
