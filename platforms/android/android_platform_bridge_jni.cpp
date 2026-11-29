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

static void JNICALL ark_jni_on_image_result(JNIEnv* env, jclass /*cls*/, jlong req_id, jint ok,
                                            jint width, jint height, jlong bytes, jstring error) {
    auto* bridge = g_bridge_service.load(std::memory_order_acquire);
    if (!bridge) return;
    runtime::ImageProcessResult res;
    res.ok = (ok != 0);
    res.width = static_cast<int32_t>(width);
    res.height = static_cast<int32_t>(height);
    res.bytes = bytes > 0 ? static_cast<uint64_t>(bytes) : 0;
    if (error && env) {
        if (const char* utf = env->GetStringUTFChars(error, nullptr)) {
            res.error = utf;
            env->ReleaseStringUTFChars(error, utf);
        }
    }
    bridge->post_image_result(static_cast<uint64_t>(req_id), std::move(res));
}

static jboolean JNICALL ark_jni_on_key_event(JNIEnv* env, jclass /*cls*/, jint key_code,
                                             jstring key_name, jint action, jint meta_state) {
    auto* bridge = g_bridge_service.load(std::memory_order_acquire);
    if (!bridge) return JNI_FALSE;
    runtime::PlatformKeyEvent ev;
    ev.key_code = static_cast<int32_t>(key_code);
    ev.action = static_cast<int32_t>(action);
    ev.shift = (meta_state & 0x1) != 0;
    ev.alt = (meta_state & 0x2) != 0;
    ev.ctrl = (meta_state & 0x1000) != 0;
    if (key_name && env) {
        if (const char* utf = env->GetStringUTFChars(key_name, nullptr)) {
            ev.key_name = utf;
            env->ReleaseStringUTFChars(key_name, utf);
        }
    }
    return bridge->dispatch_native_key_event(ev) ? JNI_TRUE : JNI_FALSE;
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

    static const JNINativeMethod kRequiredMethods[] = {
        {"nativeOnDialogResult", "(JILjava/lang/String;)V", reinterpret_cast<void*>(&ark_jni_on_dialog_result)},
        {"nativeOnPickerResult", "(JILjava/lang/String;Ljava/lang/String;)V", reinterpret_cast<void*>(&ark_jni_on_picker_result)},
    };
    if (env->RegisterNatives(local_cls, kRequiredMethods, 2) != JNI_OK) {
        env->ExceptionClear();
        env->DeleteLocalRef(local_cls);
        if (logger) logger->log(ARK_LOG_WARN, "PlatformBridge", "Could not bind Android dialog and picker callbacks");
        return;
    }

    auto optional_method = [env, local_cls](const char* name, const char* signature) -> jmethodID {
        const auto method = env->GetStaticMethodID(local_cls, name, signature);
        if (!env->ExceptionCheck()) return method;
        env->ExceptionClear();
        return nullptr;
    };
    auto register_optional = [&](const JNINativeMethod& method) {
        if (!optional_method(method.name, method.signature)) return false;
        if (env->RegisterNatives(local_cls, &method, 1) == JNI_OK) return true;
        env->ExceptionClear();
        return false;
    };
    const bool image_callback = register_optional({"nativeOnImageResult", "(JIIIJLjava/lang/String;)V",
                                                     reinterpret_cast<void*>(&ark_jni_on_image_result)});
    const bool key_callback = register_optional({"nativeOnKeyEvent", "(ILjava/lang/String;II)Z",
                                                   reinterpret_cast<void*>(&ark_jni_on_key_event)});
    const auto show_toast = optional_method("showToast", "(Ljava/lang/String;Z)V");
    const auto process_image = image_callback ? optional_method("processImageAsync", "(JLjava/lang/String;)V") : nullptr;
    const auto render_cover = image_callback ? optional_method("renderPlaceholderCoverAsync", "(JLjava/lang/String;)V") : nullptr;
    const auto block_window_input = optional_method("setWindowInputBlock", "(ZZZ)V");
    const auto forward_keys = key_callback ? optional_method("setKeyForwardingEnabled", "(Z)V") : nullptr;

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
    if (show_toast) {
        disp.show_toast = [with_jni, show_toast](const std::string& msg, bool long_dur) {
            with_jni([&](JNIEnv* jenv) {
                jstring jm = jenv->NewStringUTF(msg.c_str());
                jenv->CallStaticVoidMethod(g_platform_bridge_cls, show_toast, jm, long_dur ? JNI_TRUE : JNI_FALSE);
                jenv->DeleteLocalRef(jm);
            });
        };
    }
    if (process_image) {
        disp.process_image = [with_jni, process_image](uint64_t id, const std::string& spec_json) {
            with_jni([&](JNIEnv* jenv) {
                jstring js = jenv->NewStringUTF(spec_json.c_str());
                jenv->CallStaticVoidMethod(g_platform_bridge_cls, process_image, static_cast<jlong>(id), js);
                jenv->DeleteLocalRef(js);
            });
        };
    }
    if (render_cover) {
        disp.render_placeholder_cover = [with_jni, render_cover](uint64_t id, const std::string& spec_json) {
            with_jni([&](JNIEnv* jenv) {
                jstring js = jenv->NewStringUTF(spec_json.c_str());
                jenv->CallStaticVoidMethod(g_platform_bridge_cls, render_cover, static_cast<jlong>(id), js);
                jenv->DeleteLocalRef(js);
            });
        };
    }
    if (block_window_input) {
        disp.set_window_input_block = [with_jni, block_window_input](bool bt, bool bb, bool bk) {
            with_jni([&](JNIEnv* jenv) {
                jenv->CallStaticVoidMethod(g_platform_bridge_cls, block_window_input,
                                           bt ? JNI_TRUE : JNI_FALSE,
                                           bb ? JNI_TRUE : JNI_FALSE,
                                           bk ? JNI_TRUE : JNI_FALSE);
            });
        };
    }
    if (forward_keys) {
        disp.set_key_forwarding_enabled = [with_jni, forward_keys](bool enabled) {
            with_jni([&](JNIEnv* jenv) {
                jenv->CallStaticVoidMethod(g_platform_bridge_cls, forward_keys, enabled ? JNI_TRUE : JNI_FALSE);
            });
        };
    }

    bridge.bind_jni_dispatch(std::move(disp));
    if (logger) {
        logger->log(ARK_LOG_INFO, "PlatformBridge",
                    std::string("Bound Android ArkPlatformBridge JNI DEX bridge (SAF + AlertDialog)") +
                    ", image=" + (process_image ? "1" : "0") + ", toast=" + (show_toast ? "1" : "0") +
                    ", key=" + (forward_keys ? "1" : "0"));
    }
}

core::VfsApkAssetLister make_android_apk_asset_lister(JavaVM* vm) {
    return [vm](std::string_view prefix, bool recursive, const std::function<bool(std::string_view)>& visitor) {
        if (!vm || !g_platform_bridge_cls || !visitor) return;
        JNIEnv* jenv = nullptr;
        bool attached = false;
        if (vm->GetEnv(reinterpret_cast<void**>(&jenv), JNI_VERSION_1_6) != JNI_OK) {
            if (vm->AttachCurrentThread(&jenv, nullptr) != JNI_OK || !jenv) return;
            attached = true;
        }
        jmethodID mid = jenv->GetStaticMethodID(
            g_platform_bridge_cls, "listApkAssets", "(Ljava/lang/String;ZI)[Ljava/lang/String;");
        if (jenv->ExceptionCheck()) {
            jenv->ExceptionClear();
            mid = nullptr;
        }
        if (mid) {
            const std::string pstr(prefix);
            jstring jp = jenv->NewStringUTF(pstr.c_str());
            auto arr = reinterpret_cast<jobjectArray>(
                jenv->CallStaticObjectMethod(g_platform_bridge_cls, mid, jp,
                                             recursive ? JNI_TRUE : JNI_FALSE, static_cast<jint>(8192)));
            if (jenv->ExceptionCheck()) {
                jenv->ExceptionClear();
                arr = nullptr;
            }
            if (arr) {
                const jsize n = jenv->GetArrayLength(arr);
                for (jsize i = 0; i < n; ++i) {
                    auto jitem = reinterpret_cast<jstring>(jenv->GetObjectArrayElement(arr, i));
                    if (!jitem) continue;
                    bool keep = true;
                    if (const char* utf = jenv->GetStringUTFChars(jitem, nullptr)) {
                        keep = visitor(utf);
                        jenv->ReleaseStringUTFChars(jitem, utf);
                    }
                    jenv->DeleteLocalRef(jitem);
                    if (!keep) break;
                }
                jenv->DeleteLocalRef(arr);
            }
            if (jp) jenv->DeleteLocalRef(jp);
        }
        if (attached) vm->DetachCurrentThread();
    };
}

} // namespace ark::android
