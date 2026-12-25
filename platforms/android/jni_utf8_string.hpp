#pragma once

#include <jni.h>
#include <limits>
#include <string>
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

inline std::string jstring_to_std_utf8(JNIEnv* env, jstring js) {
    if (!env || !js || env->ExceptionCheck()) return {};
    if (env->PushLocalFrame(6) != JNI_OK) return {};
    std::string out;
    const auto decode = [&]() {
        const auto charset_class = env->FindClass("java/nio/charset/StandardCharsets");
        if (!charset_class || env->ExceptionCheck()) return;
        const auto utf8_field = env->GetStaticFieldID(charset_class, "UTF_8", "Ljava/nio/charset/Charset;");
        if (!utf8_field || env->ExceptionCheck()) return;
        const auto charset = env->GetStaticObjectField(charset_class, utf8_field);
        if (!charset || env->ExceptionCheck()) return;
        const auto string_class = env->FindClass("java/lang/String");
        if (!string_class || env->ExceptionCheck()) return;
        const auto get_bytes = env->GetMethodID(string_class, "getBytes", "(Ljava/nio/charset/Charset;)[B");
        if (!get_bytes || env->ExceptionCheck()) return;
        const auto bytes = static_cast<jbyteArray>(env->CallObjectMethod(js, get_bytes, charset));
        if (!bytes || env->ExceptionCheck()) return;
        const jsize len = env->GetArrayLength(bytes);
        if (env->ExceptionCheck() || len <= 0) return;
        out.resize(static_cast<size_t>(len));
        env->GetByteArrayRegion(bytes, 0, len, reinterpret_cast<jbyte*>(out.data()));
        if (env->ExceptionCheck()) out.clear();
    };
    decode();
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        out.clear();
    }
    env->PopLocalFrame(nullptr);
    return out;
}

} // namespace ark::android
