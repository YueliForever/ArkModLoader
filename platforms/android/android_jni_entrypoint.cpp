#include "android_entrypoint.hpp"

#include <android/log.h>

#include <utility>

namespace ark::android {
namespace {

constexpr char kDataDirName[] = "arkmodloader";

bool jni_ok(JNIEnv* env) {
    if (!env->ExceptionCheck()) return true;
    env->ExceptionClear();
    return false;
}

jobject current_application(JNIEnv* env) {
    const auto cls = env->FindClass("android/app/ActivityThread");
    if (!jni_ok(env) || !cls) return nullptr;
    const auto method = env->GetStaticMethodID(cls, "currentApplication", "()Landroid/app/Application;");
    if (!jni_ok(env) || !method) return nullptr;
    const auto app = env->CallStaticObjectMethod(cls, method);
    return jni_ok(env) ? app : nullptr;
}

std::string absolute_path(JNIEnv* env, jobject file) {
    const auto cls = env->GetObjectClass(file);
    if (!jni_ok(env) || !cls) return {};
    const auto method = env->GetMethodID(cls, "getAbsolutePath", "()Ljava/lang/String;");
    if (!jni_ok(env) || !method) return {};
    const auto path = static_cast<jstring>(env->CallObjectMethod(file, method));
    if (!jni_ok(env) || !path) return {};
    const char* utf = env->GetStringUTFChars(path, nullptr);
    if (!jni_ok(env) || !utf) return {};
    std::string result(utf);
    env->ReleaseStringUTFChars(path, utf);
    return result;
}

std::string external_files_dir(JNIEnv* env, jobject app, jclass cls) {
    const auto method = env->GetMethodID(cls, "getExternalFilesDir", "(Ljava/lang/String;)Ljava/io/File;");
    if (!jni_ok(env) || !method) return {};
    const auto name = env->NewStringUTF(kDataDirName);
    if (!jni_ok(env) || !name) return {};
    const auto file = env->CallObjectMethod(app, method, name);
    return (jni_ok(env) && file) ? absolute_path(env, file) : std::string{};
}

std::string internal_files_dir(JNIEnv* env, jobject app, jclass cls) {
    const auto method = env->GetMethodID(cls, "getFilesDir", "()Ljava/io/File;");
    if (!jni_ok(env) || !method) return {};
    const auto file = env->CallObjectMethod(app, method);
    if (!jni_ok(env) || !file) return {};
    return absolute_path(env, file);
}

std::pair<std::string, std::string> resolve_files_dirs(JNIEnv* env) {
    const auto app = current_application(env);
    if (!app) return {};
    const auto cls = env->GetObjectClass(app);
    if (!jni_ok(env) || !cls) return {};

    auto priv = internal_files_dir(env, app, cls);
    auto base = external_files_dir(env, app, cls);
    if (base.empty() && !priv.empty()) {
        base = priv + "/" + kDataDirName;
    }
    return {std::move(base), std::move(priv)};
}

class JniEntrypoint final : public AndroidEntrypoint {
public:
    explicit JniEntrypoint(JavaVM* vm) : vm_(vm) {}

    AndroidStartupOptions resolve() const override {
        JNIEnv* env = nullptr;
        if (!vm_ || vm_->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK || !env) {
            return {vm_, {}, {}};
        }
        const auto pushed = env->PushLocalFrame(16);
        if (!jni_ok(env) || pushed != JNI_OK) return {vm_, {}, {}};
        auto [base, priv] = resolve_files_dirs(env);
        env->PopLocalFrame(nullptr);
        return {vm_, std::move(base), std::move(priv)};
    }

private:
    JavaVM* vm_;
};

} // namespace
} // namespace ark::android

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void* /*reserved*/) {
    __android_log_write(ANDROID_LOG_INFO, "ArkModLoader/Bootstrap", "JNI_OnLoad invoked");
    ark::android::start_android_loader(ark::android::JniEntrypoint(vm));
    return JNI_VERSION_1_6;
}
