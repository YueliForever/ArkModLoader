#pragma once

#include <atomic>
#include <memory>
#include <string>

#include "ark/core/hal.hpp"

namespace ark::android {

std::unique_ptr<core::IBinaryImage> create_elf_binary_image(std::string target_soname = "libcocos2dcpp.so");
std::unique_ptr<core::IHookBackend> create_android_hook_backend(
    const core::IBinaryImage* image = nullptr,
    std::shared_ptr<std::atomic<bool>> dynamic_inline_gate = nullptr);
std::unique_ptr<core::ILogger> create_android_logger();
std::unique_ptr<core::IStorageProvider> create_android_storage(std::string base_files_dir);
void install_android_atrace_sink();

} // namespace ark::android
