#pragma once

#include <jni.h>

#include <string>

namespace ark::runtime {
struct RuntimeHostConfig;
}

namespace ark::android {

runtime::RuntimeHostConfig make_android_runtime_config(
    JavaVM* vm,
    const std::string& base_files_dir,
    const std::string& internal_files_dir = {});

} // namespace ark::android
