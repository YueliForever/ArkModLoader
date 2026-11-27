#include "android_platform_bridge_jni.hpp"

#include <atomic>
#include <functional>
#include <string>
#include <utility>

#include "ark/core/hal.hpp"
#include "platform_bridge/platform_bridge_service.hpp"

namespace ark::android {

namespace {

JavaVM* g_bridge_vm = nullptr;
std::atomic<runtime::PlatformBridgeService*> g_bridge_service{nullptr};
std::string g_bridge_staging_root;
jclass g_platform_bridge_cls = nullptr;

static void JNICALL ark_jni_on_dialog_result(JNIEnv* env, jclass /*cls*/, jlong req_id, jint accepted, jstring text) {
    auto* bridge = g_bridge_service.load(std::memory_order_acquire);
    if (!bridge) return;
    std::string str;
    if (text && env) {
        if (const char* utf = env->GetStringUTFChars(text, nullptr)) {
            str = utf;
            env->ReleaseStringUTFChars(text, utf);
        }
    }
    bridge->post_dialog_result(static_cast<uint64_t>(req_id), accepted != 0, std::move(str));
}

static void JNICALL ark_jni_on_picker_result(JNIEnv* env, jclass /*cls*/, jlong req_id, jint ok,
                                             jstring staged_path, jstring error) {
    auto* bridge = g_bridge_service.load(std::memory_order_acquire);
    if (!bridge) return;
    std::string path_str, err_str;
    if (staged_path && env) {
        if (const char* utf = env->GetStringUTFChars(staged_path, nullptr)) {
            path_str = utf;
            env->ReleaseStringUTFChars(staged_path, utf);
        }
    }
    if (error && env) {
        if (const char* utf = env->GetStringUTFChars(error, nullptr)) {
            err_str = utf;
            env->ReleaseStringUTFChars(error, utf);
        }
    }
    bridge->post_picker_result(static_cast<uint64_t>(req_id), ok != 0,
                               std::move(path_str), std::move(err_str));
}

} // namespace

void init_platform_bridge_activity(JavaVM* vm) {
    if (!vm || !g_platform_bridge_cls) return;
    JNIEnv* env = nullptr;
    bool attached = false;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) return;
        attached = true;
    }
    auto clear_exc = [&]() {
        if (env->ExceptionCheck()) env->ExceptionClear();
    };
    jclass cc_act = env->FindClass("org/cocos2dx/lib/Cocos2dxActivity");
    clear_exc();
    if (cc_act) {
        jmethodID get_ctx = env->GetStaticMethodID(cc_act, "getContext", "()Landroid/content/Context;");
        clear_exc();
        if (get_ctx) {
            jobject act = env->CallStaticObjectMethod(cc_act, get_ctx);
            clear_exc();
            if (act) {
                jmethodID init_mid = env->GetStaticMethodID(
                    g_platform_bridge_cls, "initialize", "(Landroid/app/Activity;Ljava/lang/String;)V");
                clear_exc();
                if (init_mid) {
                    jstring jstage = env->NewStringUTF(g_bridge_staging_root.c_str());
                    env->CallStaticVoidMethod(g_platform_bridge_cls, init_mid, act, jstage);
                    clear_exc();
                    if (jstage) env->DeleteLocalRef(jstage);
                }
                env->DeleteLocalRef(act);
            }
        }
        env->DeleteLocalRef(cc_act);
    }
    if (attached) vm->DetachCurrentThread();
}

void try_bind_platform_bridge_jni(JavaVM* vm,
                                  runtime::PlatformBridgeService& bridge,
                                  std::string staging_root,
                                  core::ILogger* logger) {
    if (!vm) return;
    g_bridge_vm = vm;
    g_bridge_service.store(&bridge, std::memory_order_release);
    g_bridge_staging_root = std::move(staging_root);

    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK || !env) return;

    jclass local_cls = env->FindClass("org/arkmodloader/bridge/ArkPlatformBridge");
    if (env->ExceptionCheck() || !local_cls) {
        env->ExceptionClear();
        if (logger) {
            logger->log(ARK_LOG_INFO, "PlatformBridge",
                        "Optional ArkPlatformBridge DEX not packaged; pure-C++ ZIP/SHA-256 asset store active");
        }
        return;
    }

    static const JNINativeMethod kMethods[] = {
        {"nativeOnDialogResult", "(JILjava/lang/String;)V", reinterpret_cast<void*>(&ark_jni_on_dialog_result)},
        {"nativeOnPickerResult", "(JILjava/lang/String;Ljava/lang/String;)V", reinterpret_cast<void*>(&ark_jni_on_picker_result)},
    };
    if (env->RegisterNatives(local_cls, kMethods, 2) != 0) {
        env->ExceptionClear();
        env->DeleteLocalRef(local_cls);
        return;
    }

    g_platform_bridge_cls = reinterpret_cast<jclass>(env->NewGlobalRef(local_cls));
    env->DeleteLocalRef(local_cls);
    init_platform_bridge_activity(vm);

    auto with_jni = [](const std::function<void(JNIEnv*)>& fn) {
        if (!g_bridge_vm || !g_platform_bridge_cls) return;
        JNIEnv* jenv = nullptr;
        bool attached = false;
        if (g_bridge_vm->GetEnv(reinterpret_cast<void**>(&jenv), JNI_VERSION_1_6) != JNI_OK) {
            if (g_bridge_vm->AttachCurrentThread(&jenv, nullptr) != JNI_OK || !jenv) return;
            attached = true;
        }
        fn(jenv);
        if (jenv->ExceptionCheck()) jenv->ExceptionClear();
        if (attached) g_bridge_vm->DetachCurrentThread();
    };

    runtime::PlatformBridgeService::JniDispatch disp;
    disp.show_alert = [with_jni](uint64_t id, const std::string& t, const std::string& m, const std::string& ok) {
        with_jni([&](JNIEnv* jenv) {
            if (jmethodID mid = jenv->GetStaticMethodID(
                    g_platform_bridge_cls, "showAlert", "(JLjava/lang/String;Ljava/lang/String;Ljava/lang/String;)V")) {
                jstring jt = jenv->NewStringUTF(t.c_str());
                jstring jm = jenv->NewStringUTF(m.c_str());
                jstring jo = jenv->NewStringUTF(ok.c_str());
                jenv->CallStaticVoidMethod(g_platform_bridge_cls, mid, static_cast<jlong>(id), jt, jm, jo);
                jenv->DeleteLocalRef(jt); jenv->DeleteLocalRef(jm); jenv->DeleteLocalRef(jo);
            }
        });
    };
    disp.show_confirm = [with_jni](uint64_t id, const std::string& t, const std::string& m,
                                   const std::string& ok, const std::string& can) {
        with_jni([&](JNIEnv* jenv) {
            if (jmethodID mid = jenv->GetStaticMethodID(
                    g_platform_bridge_cls, "showConfirm",
                    "(JLjava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V")) {
                jstring jt = jenv->NewStringUTF(t.c_str());
                jstring jm = jenv->NewStringUTF(m.c_str());
                jstring jo = jenv->NewStringUTF(ok.c_str());
                jstring jc = jenv->NewStringUTF(can.c_str());
                jenv->CallStaticVoidMethod(g_platform_bridge_cls, mid, static_cast<jlong>(id), jt, jm, jo, jc);
                jenv->DeleteLocalRef(jt); jenv->DeleteLocalRef(jm); jenv->DeleteLocalRef(jo); jenv->DeleteLocalRef(jc);
            }
        });
    };
    disp.show_text_input = [with_jni](uint64_t id, const std::string& t, const std::string& h,
                                      const std::string& init, const std::string& ok, const std::string& can) {
        with_jni([&](JNIEnv* jenv) {
            if (jmethodID mid = jenv->GetStaticMethodID(
                    g_platform_bridge_cls, "showTextInput",
                    "(JLjava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V")) {
                jstring jt = jenv->NewStringUTF(t.c_str());
                jstring jh = jenv->NewStringUTF(h.c_str());
                jstring ji = jenv->NewStringUTF(init.c_str());
                jstring jo = jenv->NewStringUTF(ok.c_str());
                jstring jc = jenv->NewStringUTF(can.c_str());
                jenv->CallStaticVoidMethod(g_platform_bridge_cls, mid, static_cast<jlong>(id), jt, jh, ji, jo, jc);
                jenv->DeleteLocalRef(jt); jenv->DeleteLocalRef(jh); jenv->DeleteLocalRef(ji);
                jenv->DeleteLocalRef(jo); jenv->DeleteLocalRef(jc);
            }
        });
    };
    disp.show_form = [with_jni](uint64_t id, const std::string& t, const std::string& msg,
                                const std::string& fields_json, const std::string& ok, const std::string& can) {
        with_jni([&](JNIEnv* jenv) {
            if (jmethodID mid = jenv->GetStaticMethodID(
                    g_platform_bridge_cls, "showForm",
                    "(JLjava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V")) {
                jstring jt = jenv->NewStringUTF(t.c_str());
                jstring jm = jenv->NewStringUTF(msg.c_str());
                jstring jf = jenv->NewStringUTF(fields_json.c_str());
                jstring jo = jenv->NewStringUTF(ok.c_str());
                jstring jc = jenv->NewStringUTF(can.c_str());
                jenv->CallStaticVoidMethod(g_platform_bridge_cls, mid, static_cast<jlong>(id), jt, jm, jf, jo, jc);
                jenv->DeleteLocalRef(jt); jenv->DeleteLocalRef(jm); jenv->DeleteLocalRef(jf);
                jenv->DeleteLocalRef(jo); jenv->DeleteLocalRef(jc);
            }
        });
    };
    disp.pick_directory = [with_jni](uint64_t id) {
        with_jni([&](JNIEnv* jenv) {
            if (jmethodID mid = jenv->GetStaticMethodID(g_platform_bridge_cls, "openSafDirectoryPicker", "(J)V")) {
                jenv->CallStaticVoidMethod(g_platform_bridge_cls, mid, static_cast<jlong>(id));
            }
        });
    };
    disp.pick_file = [with_jni](uint64_t id, const std::string& mime) {
        with_jni([&](JNIEnv* jenv) {
            if (jmethodID mid = jenv->GetStaticMethodID(g_platform_bridge_cls, "openSafFilePicker", "(JLjava/lang/String;)V")) {
                jstring jm = jenv->NewStringUTF(mime.c_str());
                jenv->CallStaticVoidMethod(g_platform_bridge_cls, mid, static_cast<jlong>(id), jm);
                jenv->DeleteLocalRef(jm);
            }
        });
    };

    bridge.bind_jni_dispatch(std::move(disp));
    if (logger) {
        logger->log(ARK_LOG_INFO, "PlatformBridge",
                    "Bound Android ArkPlatformBridge JNI DEX bridge (SAF + AlertDialog active)");
    }
}

} // namespace ark::android
