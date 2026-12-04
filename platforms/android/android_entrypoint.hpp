#pragma once

#include <jni.h>

#include <string>

namespace ark::android {

struct AndroidStartupOptions {
    JavaVM* vm = nullptr;
    std::string base_files_dir;
    std::string internal_files_dir; /* App-private /data/user/0/<pkg>/files for Android 14+ 0400 DCL */
};

class AndroidEntrypoint {
public:
    virtual ~AndroidEntrypoint() = default;
    virtual AndroidStartupOptions resolve() const = 0;
};

void start_android_loader(const AndroidEntrypoint& entrypoint);

} // namespace ark::android
