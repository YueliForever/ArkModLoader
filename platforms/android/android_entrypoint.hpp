#pragma once

#include <jni.h>

#include <string>

namespace ark::android {

struct AndroidStartupOptions {
    JavaVM* vm = nullptr;
    std::string base_files_dir;
};

class AndroidEntrypoint {
public:
    virtual ~AndroidEntrypoint() = default;
    virtual AndroidStartupOptions resolve() const = 0;
};

void start_android_loader(const AndroidEntrypoint& entrypoint);

} // namespace ark::android
