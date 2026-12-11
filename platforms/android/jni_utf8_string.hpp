#pragma once

#include <jni.h>
#include <limits>
#include <string_view>

namespace ark::android {

inline jstring new_jni_utf8_string(JNIEnv* env, std::string_view utf8) {
    if (!env || env->ExceptionCheck() || utf8.size() > static_cast<size_t>(std::numeric_limits<jsize>::max())) {
        return nullptr;
    }
    if (env->PushLocalFrame(5) != JNI_OK) return nullptr;
    const auto create = [&]() -> jstring {
        const auto length = static_cast<jsize>(utf8.size());
        const auto bytes = env->NewByteArray(length);
        if (!bytes || env->ExceptionCheck()) return nullptr;
        if (length) env->SetByteArrayRegion(bytes, 0, length, reinterpret_cast<const jbyte*>(utf8.data()));
        if (env->ExceptionCheck()) return nullptr;
        const auto charset_class = env->FindClass("java/nio/charset/StandardCharsets");
        if (!charset_class || env->ExceptionCheck()) return nullptr;
        const auto utf8_field = env->GetStaticFieldID(charset_class, "UTF_8", "Ljava/nio/charset/Charset;");
        if (!utf8_field || env->ExceptionCheck()) return nullptr;
        const auto charset = env->GetStaticObjectField(charset_class, utf8_field);
        if (!charset || env->ExceptionCheck()) return nullptr;
        const auto string_class = env->FindClass("java/lang/String");
        if (!string_class || env->ExceptionCheck()) return nullptr;
        const auto ctor = env->GetMethodID(string_class, "<init>", "([BLjava/nio/charset/Charset;)V");
        if (!ctor || env->ExceptionCheck()) return nullptr;
        return static_cast<jstring>(env->NewObject(string_class, ctor, bytes, charset));
    };
    const auto result = create();
    return static_cast<jstring>(env->PopLocalFrame(env->ExceptionCheck() ? nullptr : result));
}

} // namespace ark::android
