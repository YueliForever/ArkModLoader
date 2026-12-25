#include "android_platform_bridge_jni.hpp"
#include "jni_utf8_string.hpp"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <signal.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

#include "ark/core/hal.hpp"
#include "ark/core/json.hpp"
#include "host/runtime_host.hpp"
#include "platform_bridge/platform_bridge_service.hpp"

namespace ark::android {

namespace {

JavaVM* g_bridge_vm = nullptr;
std::string g_bridge_staging_root;
jclass g_platform_bridge_cls = nullptr;
std::atomic<bool> g_static_bridge_active{false};

static void JNICALL ark_jni_on_dialog_result(JNIEnv* env, jclass /*cls*/, jlong req_id, jint accepted, jstring text) {
    std::string str = jstring_to_std_utf8(env, text);
    auto bridge = runtime::PlatformBridgeService::acquire_callback_target();
    if (!bridge) return;
    bridge->post_dialog_result(static_cast<uint64_t>(req_id), accepted != 0, std::move(str));
}

static void JNICALL ark_jni_on_picker_result(JNIEnv* env, jclass /*cls*/, jlong req_id, jint ok,
                                             jstring staged_path, jstring error) {
    std::string path_str = jstring_to_std_utf8(env, staged_path);
    std::string err_str = jstring_to_std_utf8(env, error);
    auto bridge = runtime::PlatformBridgeService::acquire_callback_target();
    if (!bridge) return;
    bridge->post_picker_result(static_cast<uint64_t>(req_id), ok != 0,
                               std::move(path_str), std::move(err_str));
}

static void JNICALL ark_jni_on_image_result(JNIEnv* env, jclass /*cls*/, jlong req_id, jint ok,
                                            jint width, jint height, jlong bytes, jstring error) {
    runtime::ImageProcessResult res;
    res.ok = (ok != 0);
    res.width = static_cast<int32_t>(width);
    res.height = static_cast<int32_t>(height);
    res.bytes = bytes > 0 ? static_cast<uint64_t>(bytes) : 0;
    res.error = jstring_to_std_utf8(env, error);
    auto bridge = runtime::PlatformBridgeService::acquire_callback_target();
    if (!bridge) return;
    bridge->post_image_result(static_cast<uint64_t>(req_id), std::move(res));
}

static void with_bridge_jni(const std::function<void(JNIEnv*)>& fn) {
    if (!g_bridge_vm || !g_platform_bridge_cls) return;
    JNIEnv* jenv = nullptr;
    bool attached = false;
    if (g_bridge_vm->GetEnv(reinterpret_cast<void**>(&jenv), JNI_VERSION_1_6) != JNI_OK) {
        if (g_bridge_vm->AttachCurrentThread(&jenv, nullptr) != JNI_OK || !jenv) return;
        attached = true;
    }
    if (jenv->PushLocalFrame(32) == JNI_OK) {
        fn(jenv);
        jenv->PopLocalFrame(nullptr);
    }
    if (jenv->ExceptionCheck()) jenv->ExceptionClear();
    if (attached) g_bridge_vm->DetachCurrentThread();
}

static jboolean dispatch_key(JNIEnv* env, jlong id, jint key_code, jstring key_name, jint action, jint meta_state) {
    runtime::PlatformKeyEvent ev;
    ev.key_code = static_cast<int32_t>(key_code);
    ev.action = static_cast<int32_t>(action);
    ev.shift = (meta_state & 0x1) != 0;
    ev.alt = (meta_state & 0x2) != 0;
    ev.ctrl = (meta_state & 0x1000) != 0;
    ev.key_name = jstring_to_std_utf8(env, key_name);
    try {
        using Bridge = runtime::PlatformBridgeService;
        if (!id) return Bridge::dispatch_native_key_event(ev) ? JNI_TRUE : JNI_FALSE;
        const auto claim = env->GetStaticMethodID(g_platform_bridge_cls, "claimKeyEvent", "(J)Z");
        if (env->ExceptionCheck() || !claim) {
            env->ExceptionClear();
            return JNI_FALSE;
        }
        const auto finish = env->GetStaticMethodID(g_platform_bridge_cls, "finishKeyEvent", "(JZ)V");
        if (env->ExceptionCheck() || !finish) {
            env->ExceptionClear();
            return JNI_FALSE;
        }
        return Bridge::post_native_key_event(std::move(ev), [id, claim] {
            bool accepted = false;
            with_bridge_jni([&](JNIEnv* gl) {
                accepted = gl->CallStaticBooleanMethod(g_platform_bridge_cls, claim, id) == JNI_TRUE;
            });
            return accepted;
        }, [id, finish](bool consumed) {
            with_bridge_jni([&](JNIEnv* gl) {
                gl->CallStaticVoidMethod(g_platform_bridge_cls, finish, id, consumed ? JNI_TRUE : JNI_FALSE);
            });
        }) ? JNI_TRUE : JNI_FALSE;
    } catch (...) {
        // A failed listener must not unwind through the JNI boundary.
        return JNI_FALSE;
    }
}

static jboolean JNICALL ark_jni_on_key_event(JNIEnv* env, jclass /*cls*/, jint key_code,
                                             jstring key_name, jint action, jint meta_state) {
    return dispatch_key(env, 0, key_code, key_name, action, meta_state);
}

static jboolean JNICALL ark_jni_post_key_event(JNIEnv* env, jclass, jlong id, jint key_code,
                                               jstring key_name, jint action, jint meta_state) {
    return dispatch_key(env, id, key_code, key_name, action, meta_state);
}

static void JNICALL ark_jni_on_update_progress(JNIEnv* env, jclass /*cls*/, jlong req_id,
                                               jint percent, jstring stage) {
    std::string stage_str = jstring_to_std_utf8(env, stage);
    auto bridge = runtime::PlatformBridgeService::acquire_callback_target();
    if (!bridge) return;
    bridge->post_update_progress(static_cast<uint64_t>(req_id),
                                 percent > 0 ? static_cast<uint32_t>(percent) : 0u,
                                 std::move(stage_str));
}

static void JNICALL ark_jni_on_update_result(JNIEnv* env, jclass /*cls*/, jlong req_id,
                                             jint ok, jstring output_path, jstring message) {
    std::string path_str = jstring_to_std_utf8(env, output_path);
    std::string msg_str = jstring_to_std_utf8(env, message);
    auto bridge = runtime::PlatformBridgeService::acquire_callback_target();
    if (!bridge) return;
    bridge->post_update_result(static_cast<uint64_t>(req_id), ok != 0,
                               std::move(path_str), std::move(msg_str));
}

static jstring JNICALL ark_jni_on_escape_hatch_action(JNIEnv* env, jclass /*cls*/, jint action) {
    auto* host = runtime::RuntimeHost::active_instance();
    if (!host) {
        return env ? new_jni_utf8_string(env, "ERR:RuntimeHost inactive") : nullptr;
    }
    runtime::EscapeHatchAction act = runtime::EscapeHatchAction::SafeModeRestart;
    if (action == 1) act = runtime::EscapeHatchAction::DisableRecentModAndRestart;
    else if (action == 2) act = runtime::EscapeHatchAction::ExportLogs;
    const auto res = host->execute_escape_hatch_action(act);
    const std::string out = res.ok
        ? ("OK:" + (!res.artifact_path.empty() ? res.artifact_path : res.detail))
        : ("ERR:" + res.detail);
    return env ? new_jni_utf8_string(env, out) : nullptr;
}

static void JNICALL ark_jni_on_external_file_imported(JNIEnv* env, jclass /*cls*/, jstring staged_path) {
    auto* host = runtime::RuntimeHost::active_instance();
    if (!host || !staged_path || !env) return;
    std::string path_str = jstring_to_std_utf8(env, staged_path);
    if (!path_str.empty()) {
        host->notify_external_archive_dropped(std::move(path_str));
    }
}

static void JNICALL ark_jni_on_storage_permission_granted(JNIEnv* /*env*/, jclass /*cls*/) {
    auto* host = runtime::RuntimeHost::active_instance();
    if (!host || !host->loader()) return;
    (void)host->loader()->mod_bus().publish("ark.android", "ark.android.storage_permission_granted", "{}");
}

void copy_cstr_field(char* dst, size_t cap, const std::string& src) {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

bool dump_logcat_pid(const std::filesystem::path& dest_file, int64_t pid) {
    if (pid <= 0) return false;
    int fd = open(dest_file.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    const std::string pid_s = std::to_string(pid);
    pid_t child = fork();
    if (child == 0) {
        if (dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(1);
        close(fd);
        execl("/system/bin/logcat", "logcat", "-d", "-v", "threadtime",
              "-b", "main", "-b", "system", "-b", "crash",
              "--pid", pid_s.c_str(), "*:V", static_cast<char*>(nullptr));
        _exit(127);
    }
    close(fd);
    if (child > 0) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        int status = 0;
        for (;;) {
            const pid_t r = waitpid(child, &status, WNOHANG);
            if (r == child) return true;
            if (r < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                (void)kill(child, SIGKILL);
                while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
                return false;
            }
            usleep(20000);
        }
    }
    return false;
}

bool log_file_contains_fatal(const std::filesystem::path& p) {
    std::ifstream in(p);
    std::string line;
    while (std::getline(in, line)) {
        if (line.find("AndroidRuntime: FATAL EXCEPTION:") != std::string::npos ||
            (line.find(" F libc") != std::string::npos && line.find("Fatal signal ") != std::string::npos)) {
            return true;
        }
    }
    return false;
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
                jclass activity_cls = env->FindClass("android/app/Activity");
                clear_exc();
                const bool is_activity = activity_cls && env->IsInstanceOf(act, activity_cls) == JNI_TRUE;
                clear_exc();
                if (is_activity) {
                    jmethodID init_mid = env->GetStaticMethodID(
                        g_platform_bridge_cls, "initialize", "(Landroid/app/Activity;Ljava/lang/String;)V");
                    clear_exc();
                    if (init_mid) {
                        jstring jstage = new_jni_utf8_string(env, g_bridge_staging_root);
                        if (!env->ExceptionCheck()) {
                            env->CallStaticVoidMethod(g_platform_bridge_cls, init_mid, act, jstage);
                        }
                        clear_exc();
                        if (jstage) env->DeleteLocalRef(jstage);
                    }
                }
                if (activity_cls) env->DeleteLocalRef(activity_cls);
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
    (void)register_optional({"nativeOnWindowFocus", "(Z)V",
        reinterpret_cast<void*>(+[](JNIEnv*, jclass, jboolean focused) {
            if (auto target = runtime::PlatformBridgeService::acquire_callback_target())
                target->report_window_focus(focused == JNI_TRUE);
        })});
    const bool image_callback = register_optional({"nativeOnImageResult", "(JIIIJLjava/lang/String;)V",
                                                     reinterpret_cast<void*>(&ark_jni_on_image_result)});
    const bool posted_keys = register_optional({"nativePostKeyEvent", "(JILjava/lang/String;II)Z",
                                                reinterpret_cast<void*>(&ark_jni_post_key_event)});
    const bool key_callback = register_optional({"nativeOnKeyEvent", "(ILjava/lang/String;II)Z",
                                                   reinterpret_cast<void*>(&ark_jni_on_key_event)});
    const bool upd_prog_cb = register_optional({"nativeOnUpdateProgress", "(JILjava/lang/String;)V",
                                                reinterpret_cast<void*>(&ark_jni_on_update_progress)});
    const bool upd_res_cb = register_optional({"nativeOnUpdateResult", "(JILjava/lang/String;Ljava/lang/String;)V",
                                               reinterpret_cast<void*>(&ark_jni_on_update_result)});
    (void)register_optional({"nativeOnEscapeHatchAction", "(I)Ljava/lang/String;",
                             reinterpret_cast<void*>(&ark_jni_on_escape_hatch_action)});
    (void)register_optional({"nativeOnExternalFileImported", "(Ljava/lang/String;)V",
                             reinterpret_cast<void*>(&ark_jni_on_external_file_imported)});
    (void)register_optional({"nativeOnStoragePermissionGranted", "()V",
                             reinterpret_cast<void*>(&ark_jni_on_storage_permission_granted)});
    const auto show_alert_m = optional_method("showAlert", "(JLjava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    const auto show_confirm_m = optional_method(
        "showConfirm", "(JLjava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    const auto show_text_input_m = optional_method(
        "showTextInput", "(JLjava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    const auto show_form_m = optional_method(
        "showForm", "(JLjava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    const auto pick_dir_m = optional_method("openSafDirectoryPicker", "(J)V");
    const auto pick_file_m = optional_method("openSafFilePicker", "(JLjava/lang/String;)V");
    const auto show_toast = optional_method("showToast", "(Ljava/lang/String;Z)V");
    const auto process_image = image_callback ? optional_method("processImageAsync", "(JLjava/lang/String;)V") : nullptr;
    const auto render_cover = image_callback ? optional_method("renderPlaceholderCoverAsync", "(JLjava/lang/String;)V") : nullptr;
    const auto block_window_input = optional_method("setWindowInputBlock", "(ZZZ)V");
    const auto forward_keys = (key_callback || posted_keys) ? optional_method("setKeyForwardingEnabled", "(Z)V") : nullptr;
    const auto get_app_info = optional_method("getHostAppInfoJson", "()Ljava/lang/String;");
    const auto copy_clip = optional_method("copyToClipboard", "(Ljava/lang/String;)Ljava/lang/String;");
    const auto open_url_m = optional_method("openUrl", "(Ljava/lang/String;)Ljava/lang/String;");
    const auto collect_exit = optional_method("collectExitInfo", "(Ljava/lang/String;IJJ)Z");
    const auto repack_apk = (upd_prog_cb && upd_res_cb)
                                ? optional_method("repackageAndInstallApkAsync", "(JLjava/lang/String;)V")
                                : nullptr;
    const auto get_safe_area = optional_method("getSafeAreaInsetsNormalized", "()[F");
    const auto export_file_to_dir = optional_method(
        "exportFileToDirectoryAsync", "(JLjava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");

    if (g_platform_bridge_cls) {
        env->DeleteGlobalRef(g_platform_bridge_cls);
        g_platform_bridge_cls = nullptr;
    }
    g_platform_bridge_cls = reinterpret_cast<jclass>(env->NewGlobalRef(local_cls));
    env->DeleteLocalRef(local_cls);
    init_platform_bridge_activity(vm);

    auto with_jni = &with_bridge_jni;
    auto fail_dialog = [](uint64_t id, const char* msg) {
        if (auto target = runtime::PlatformBridgeService::acquire_callback_target()) {
            target->post_dialog_result(id, false, msg);
        }
    };
    auto fail_picker = [](uint64_t id, const char* msg) {
        if (auto target = runtime::PlatformBridgeService::acquire_callback_target()) {
            target->post_picker_result(id, false, "", msg);
        }
    };
    auto fail_image = [](uint64_t id, const char* msg) {
        if (auto target = runtime::PlatformBridgeService::acquire_callback_target()) {
            runtime::ImageProcessResult res;
            res.ok = false;
            res.error = msg ? msg : "JNI image dispatch failed";
            target->post_image_result(id, std::move(res));
        }
    };
    auto fail_update = [](uint64_t id, const char* msg) {
        if (auto target = runtime::PlatformBridgeService::acquire_callback_target()) {
            target->post_update_result(id, false, "", msg ? msg : "JNI update dispatch failed");
        }
    };

    runtime::PlatformBridgeService::JniDispatch disp;
    disp.platform_name = "android";
    if (show_alert_m) {
        disp.show_alert = [with_jni, show_alert_m, fail_dialog](uint64_t id, const std::string& t, const std::string& m, const std::string& ok) {
            bool dispatched = false;
            with_jni([&](JNIEnv* jenv) {
                jstring jt = new_jni_utf8_string(jenv, t);
                jstring jm = new_jni_utf8_string(jenv, m);
                jstring jo = new_jni_utf8_string(jenv, ok);
                if (!jenv->ExceptionCheck()) {
                    jenv->CallStaticVoidMethod(g_platform_bridge_cls, show_alert_m, static_cast<jlong>(id), jt, jm, jo);
                    dispatched = !jenv->ExceptionCheck();
                }
                if (jt) jenv->DeleteLocalRef(jt);
                if (jm) jenv->DeleteLocalRef(jm);
                if (jo) jenv->DeleteLocalRef(jo);
            });
            if (!dispatched) fail_dialog(id, "JNI showAlert failed");
        };
    }
    if (show_confirm_m) {
        disp.show_confirm = [with_jni, show_confirm_m, fail_dialog](uint64_t id, const std::string& t, const std::string& m,
                                                                    const std::string& ok, const std::string& can) {
            bool dispatched = false;
            with_jni([&](JNIEnv* jenv) {
                jstring jt = new_jni_utf8_string(jenv, t);
                jstring jm = new_jni_utf8_string(jenv, m);
                jstring jo = new_jni_utf8_string(jenv, ok);
                jstring jc = new_jni_utf8_string(jenv, can);
                if (!jenv->ExceptionCheck()) {
                    jenv->CallStaticVoidMethod(g_platform_bridge_cls, show_confirm_m, static_cast<jlong>(id), jt, jm, jo, jc);
                    dispatched = !jenv->ExceptionCheck();
                }
                if (jt) jenv->DeleteLocalRef(jt);
                if (jm) jenv->DeleteLocalRef(jm);
                if (jo) jenv->DeleteLocalRef(jo);
                if (jc) jenv->DeleteLocalRef(jc);
            });
            if (!dispatched) fail_dialog(id, "JNI showConfirm failed");
        };
    }
    if (show_text_input_m) {
        disp.show_text_input = [with_jni, show_text_input_m, fail_dialog](uint64_t id, const std::string& t, const std::string& h,
                                                                          const std::string& init, const std::string& ok, const std::string& can) {
            bool dispatched = false;
            with_jni([&](JNIEnv* jenv) {
                jstring jt = new_jni_utf8_string(jenv, t);
                jstring jh = new_jni_utf8_string(jenv, h);
                jstring ji = new_jni_utf8_string(jenv, init);
                jstring jo = new_jni_utf8_string(jenv, ok);
                jstring jc = new_jni_utf8_string(jenv, can);
                if (!jenv->ExceptionCheck()) {
                    jenv->CallStaticVoidMethod(g_platform_bridge_cls, show_text_input_m, static_cast<jlong>(id), jt, jh, ji, jo, jc);
                    dispatched = !jenv->ExceptionCheck();
                }
                if (jt) jenv->DeleteLocalRef(jt);
                if (jh) jenv->DeleteLocalRef(jh);
                if (ji) jenv->DeleteLocalRef(ji);
                if (jo) jenv->DeleteLocalRef(jo);
                if (jc) jenv->DeleteLocalRef(jc);
            });
            if (!dispatched) fail_dialog(id, "JNI showTextInput failed");
        };
    }
    if (show_form_m) {
        disp.show_form = [with_jni, show_form_m, fail_dialog](uint64_t id, const std::string& t, const std::string& msg,
                                                              const std::string& fields_json, const std::string& ok, const std::string& can) {
            bool dispatched = false;
            with_jni([&](JNIEnv* jenv) {
                jstring jt = new_jni_utf8_string(jenv, t);
                jstring jm = new_jni_utf8_string(jenv, msg);
                jstring jf = new_jni_utf8_string(jenv, fields_json);
                jstring jo = new_jni_utf8_string(jenv, ok);
                jstring jc = new_jni_utf8_string(jenv, can);
                if (!jenv->ExceptionCheck()) {
                    jenv->CallStaticVoidMethod(g_platform_bridge_cls, show_form_m, static_cast<jlong>(id), jt, jm, jf, jo, jc);
                    dispatched = !jenv->ExceptionCheck();
                }
                if (jt) jenv->DeleteLocalRef(jt);
                if (jm) jenv->DeleteLocalRef(jm);
                if (jf) jenv->DeleteLocalRef(jf);
                if (jo) jenv->DeleteLocalRef(jo);
                if (jc) jenv->DeleteLocalRef(jc);
            });
            if (!dispatched) fail_dialog(id, "JNI showForm failed");
        };
    }
    if (pick_dir_m) {
        disp.pick_directory = [with_jni, pick_dir_m, fail_picker](uint64_t id) {
            bool dispatched = false;
            with_jni([&](JNIEnv* jenv) {
                if (!jenv->ExceptionCheck()) {
                    jenv->CallStaticVoidMethod(g_platform_bridge_cls, pick_dir_m, static_cast<jlong>(id));
                    dispatched = !jenv->ExceptionCheck();
                }
            });
            if (!dispatched) fail_picker(id, "JNI openSafDirectoryPicker failed");
        };
    }
    if (pick_file_m) {
        disp.pick_file = [with_jni, pick_file_m, fail_picker](uint64_t id, const std::string& mime) {
            bool dispatched = false;
            with_jni([&](JNIEnv* jenv) {
                jstring jm = new_jni_utf8_string(jenv, mime);
                if (!jenv->ExceptionCheck()) {
                    jenv->CallStaticVoidMethod(g_platform_bridge_cls, pick_file_m, static_cast<jlong>(id), jm);
                    dispatched = !jenv->ExceptionCheck();
                }
                if (jm) jenv->DeleteLocalRef(jm);
            });
            if (!dispatched) fail_picker(id, "JNI openSafFilePicker failed");
        };
    }
    if (export_file_to_dir) {
        disp.export_file_to_directory = [with_jni, export_file_to_dir, fail_picker](
                uint64_t id, const std::string& src_path,
                const std::string& suggested_name, const std::string& mime) {
            bool dispatched = false;
            with_jni([&](JNIEnv* jenv) {
                jstring js = new_jni_utf8_string(jenv, src_path);
                jstring jn = new_jni_utf8_string(jenv, suggested_name);
                jstring jm = new_jni_utf8_string(jenv, mime);
                if (!jenv->ExceptionCheck()) {
                    jenv->CallStaticVoidMethod(g_platform_bridge_cls, export_file_to_dir,
                                               static_cast<jlong>(id), js, jn, jm);
                    dispatched = !jenv->ExceptionCheck();
                }
                if (js) jenv->DeleteLocalRef(js);
                if (jn) jenv->DeleteLocalRef(jn);
                if (jm) jenv->DeleteLocalRef(jm);
            });
            if (!dispatched) fail_picker(id, "JNI exportFileToDirectoryAsync failed");
        };
    }
    if (show_toast) {
        disp.show_toast = [with_jni, show_toast](const std::string& msg, bool long_dur) {
            with_jni([&](JNIEnv* jenv) {
                jstring jm = new_jni_utf8_string(jenv, msg);
                if (!jm || jenv->ExceptionCheck()) {
                    if (jm) jenv->DeleteLocalRef(jm);
                    return;
                }
                jenv->CallStaticVoidMethod(g_platform_bridge_cls, show_toast, jm, long_dur ? JNI_TRUE : JNI_FALSE);
                jenv->DeleteLocalRef(jm);
            });
        };
    }
    if (process_image) {
        disp.process_image = [with_jni, process_image, fail_image](uint64_t id, const std::string& spec_json) {
            bool dispatched = false;
            with_jni([&](JNIEnv* jenv) {
                jstring js = new_jni_utf8_string(jenv, spec_json);
                if (js && !jenv->ExceptionCheck()) {
                    jenv->CallStaticVoidMethod(g_platform_bridge_cls, process_image, static_cast<jlong>(id), js);
                    dispatched = !jenv->ExceptionCheck();
                }
                if (js) jenv->DeleteLocalRef(js);
            });
            if (!dispatched) fail_image(id, "JNI processImageAsync failed");
        };
    }
    if (render_cover) {
        disp.render_placeholder_cover = [with_jni, render_cover, fail_image](uint64_t id, const std::string& spec_json) {
            bool dispatched = false;
            with_jni([&](JNIEnv* jenv) {
                jstring js = new_jni_utf8_string(jenv, spec_json);
                if (js && !jenv->ExceptionCheck()) {
                    jenv->CallStaticVoidMethod(g_platform_bridge_cls, render_cover, static_cast<jlong>(id), js);
                    dispatched = !jenv->ExceptionCheck();
                }
                if (js) jenv->DeleteLocalRef(js);
            });
            if (!dispatched) fail_image(id, "JNI renderPlaceholderCoverAsync failed");
        };
    }
    if (block_window_input) {
        disp.set_window_input_block = [with_jni, block_window_input](bool bt, bool bb, bool bk) {
            with_jni([&](JNIEnv* jenv) {
                if (jenv->ExceptionCheck()) return;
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
                if (jenv->ExceptionCheck()) return;
                jenv->CallStaticVoidMethod(g_platform_bridge_cls, forward_keys, enabled ? JNI_TRUE : JNI_FALSE);
            });
        };
    }
    if (get_app_info) {
        disp.get_host_app_info = [with_jni, get_app_info](ArkHostAppInfo& info) -> bool {
            std::string json_str;
            with_jni([&](JNIEnv* jenv) {
                if (jenv->ExceptionCheck()) return;
                auto jres = reinterpret_cast<jstring>(jenv->CallStaticObjectMethod(g_platform_bridge_cls, get_app_info));
                if (jres && !jenv->ExceptionCheck()) {
                    json_str = jstring_to_std_utf8(jenv, jres);
                }
                if (jres) jenv->DeleteLocalRef(jres);
            });
            auto parsed = core::json::parse(json_str);
            if (!parsed || !parsed->is_obj()) return false;
            auto get_s = [&](std::string_view k) -> std::string {
                if (const auto* v = parsed->find(k)) return v->as_str();
                return {};
            };
            copy_cstr_field(info.platform, sizeof(info.platform), "android");
            copy_cstr_field(info.arch, sizeof(info.arch), "arm64-v8a");
            copy_cstr_field(info.package_id, sizeof(info.package_id), get_s("package_id"));
            copy_cstr_field(info.original_bundle_id, sizeof(info.original_bundle_id), get_s("original_bundle_id"));
            copy_cstr_field(info.app_version, sizeof(info.app_version), get_s("app_version"));
            copy_cstr_field(info.app_build, sizeof(info.app_build), get_s("app_build"));
            copy_cstr_field(info.source_path, sizeof(info.source_path), get_s("source_path"));
            copy_cstr_field(info.signing_cert_sha256, sizeof(info.signing_cert_sha256), get_s("signing_cert_sha256"));
            if (const auto* v = parsed->find("can_request_package_installs")) {
                info.can_request_package_installs = v->as_bool(false) ? 1u : 0u;
            }
            info.has_static_bridge = g_static_bridge_active.load(std::memory_order_acquire) ? 1u : 0u;
            return true;
        };
    }
    if (copy_clip) {
        disp.copy_text_to_clipboard = [with_jni, copy_clip](const std::string& text, std::string& err) -> bool {
            std::string res = "Clipboard call failed";
            with_jni([&](JNIEnv* jenv) {
                jstring jt = new_jni_utf8_string(jenv, text);
                if (jt && !jenv->ExceptionCheck()) {
                    auto jres = reinterpret_cast<jstring>(jenv->CallStaticObjectMethod(g_platform_bridge_cls, copy_clip, jt));
                    if (jres && !jenv->ExceptionCheck()) {
                        res = jstring_to_std_utf8(jenv, jres);
                    }
                    if (jres) jenv->DeleteLocalRef(jres);
                }
                if (jt) jenv->DeleteLocalRef(jt);
            });
            if (!res.empty()) {
                err = std::move(res);
                return false;
            }
            return true;
        };
    }
    if (open_url_m) {
        disp.open_url = [with_jni, open_url_m](const std::string& url, std::string& err) -> bool {
            std::string res = "openUrl call failed";
            with_jni([&](JNIEnv* jenv) {
                jstring ju = new_jni_utf8_string(jenv, url);
                if (ju && !jenv->ExceptionCheck()) {
                    auto jres = reinterpret_cast<jstring>(jenv->CallStaticObjectMethod(g_platform_bridge_cls, open_url_m, ju));
                    if (jres && !jenv->ExceptionCheck()) {
                        res = jstring_to_std_utf8(jenv, jres);
                    }
                    if (jres) jenv->DeleteLocalRef(jres);
                }
                if (ju) jenv->DeleteLocalRef(ju);
            });
            if (!res.empty()) {
                err = std::move(res);
                return false;
            }
            return true;
        };
    }
    disp.collect_platform_diagnostics =
        [with_jni, collect_exit](const std::string& session_dir, int64_t prev_pid,
                                 int64_t prev_start_ms, int64_t cur_start_ms,
                                 bool& out_prev_crash, std::string& /*err*/) -> bool {
            namespace fs = std::filesystem;
            std::error_code ec;
            const fs::path dir(session_dir);
            fs::create_directories(dir, ec);
            (void)dump_logcat_pid(dir / "game-logcat.log", static_cast<int64_t>(getpid()));
            bool fatal_log = false;
            if (prev_pid > 0 && prev_pid != static_cast<int64_t>(getpid())) {
                const fs::path rec = dir / "logcat-recovered.log";
                if (dump_logcat_pid(rec, prev_pid)) {
                    fatal_log = log_file_contains_fatal(rec);
                }
            }
            bool exit_crash = false;
            if (collect_exit) {
                with_jni([&](JNIEnv* jenv) {
                    jstring jd = new_jni_utf8_string(jenv, session_dir);
                    if (jd && !jenv->ExceptionCheck()) {
                        jboolean b = jenv->CallStaticBooleanMethod(
                            g_platform_bridge_cls, collect_exit, jd,
                            static_cast<jint>(prev_pid), static_cast<jlong>(prev_start_ms),
                            static_cast<jlong>(cur_start_ms));
                        if (!jenv->ExceptionCheck()) exit_crash = (b == JNI_TRUE);
                    }
                    if (jd) jenv->DeleteLocalRef(jd);
                });
            }
            out_prev_crash = exit_crash || fatal_log;
            return true;
        };
    if (repack_apk) {
        disp.repackage_and_install_update = [with_jni, repack_apk, fail_update](uint64_t id, const std::string& spec_json) {
            bool dispatched = false;
            with_jni([&](JNIEnv* jenv) {
                jstring js = new_jni_utf8_string(jenv, spec_json);
                if (js && !jenv->ExceptionCheck()) {
                    jenv->CallStaticVoidMethod(g_platform_bridge_cls, repack_apk, static_cast<jlong>(id), js);
                    dispatched = !jenv->ExceptionCheck();
                }
                if (js) jenv->DeleteLocalRef(js);
            });
            if (!dispatched) fail_update(id, "JNI repackageAndInstallApkAsync failed");
        };
    }
    if (get_safe_area) {
        disp.get_safe_area_insets_normalized =
            [with_jni, get_safe_area](runtime::SafeAreaInsets& out_norm) -> bool {
                bool ok = false;
                with_jni([&](JNIEnv* jenv) {
                    if (jenv->ExceptionCheck()) return;
                    auto jarr = reinterpret_cast<jfloatArray>(
                        jenv->CallStaticObjectMethod(g_platform_bridge_cls, get_safe_area));
                    if (jarr && !jenv->ExceptionCheck() && jenv->GetArrayLength(jarr) >= 4) {
                        jfloat vals[4]{};
                        jenv->GetFloatArrayRegion(jarr, 0, 4, vals);
                        if (!jenv->ExceptionCheck()) {
                            out_norm.top = vals[0];
                            out_norm.bottom = vals[1];
                            out_norm.left = vals[2];
                            out_norm.right = vals[3];
                            ok = true;
                        }
                    }
                    if (jarr) jenv->DeleteLocalRef(jarr);
                });
                return ok;
            };
    }

    bridge.bind_jni_dispatch(std::move(disp));
    if (logger) {
        logger->log(ARK_LOG_INFO, "PlatformBridge",
                    std::string("Bound Android ArkPlatformBridge JNI DEX bridge (SAF + AlertDialog)") +
                    ", image=" + (process_image ? "1" : "0") + ", toast=" + (show_toast ? "1" : "0") +
                    ", key=" + (forward_keys ? "1" : "0") + ", updater=" + (repack_apk ? "1" : "0"));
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
        if (jenv->PushLocalFrame(16) == JNI_OK) {
            jmethodID mid = jenv->GetStaticMethodID(
                g_platform_bridge_cls, "listApkAssets", "(Ljava/lang/String;ZI)[Ljava/lang/String;");
            if (jenv->ExceptionCheck()) {
                jenv->ExceptionClear();
                mid = nullptr;
            }
            if (mid) {
                jstring jp = new_jni_utf8_string(jenv, prefix);
                if (jp && !jenv->ExceptionCheck()) {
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
                            if (jenv->ExceptionCheck()) {
                                jenv->ExceptionClear();
                                if (jitem) jenv->DeleteLocalRef(jitem);
                                break;
                            }
                            if (!jitem) continue;
                            const std::string item_utf8 = jstring_to_std_utf8(jenv, jitem);
                            jenv->DeleteLocalRef(jitem);
                            if (!item_utf8.empty() && !visitor(item_utf8)) break;
                        }
                        jenv->DeleteLocalRef(arr);
                    }
                } else if (jenv->ExceptionCheck()) {
                    jenv->ExceptionClear();
                }
                if (jp) jenv->DeleteLocalRef(jp);
            }
            jenv->PopLocalFrame(nullptr);
        }
        if (attached) vm->DetachCurrentThread();
    };
}

void set_android_static_bridge_active(bool active) noexcept {
    g_static_bridge_active.store(active, std::memory_order_release);
}

bool is_android_static_bridge_active() noexcept {
    return g_static_bridge_active.load(std::memory_order_acquire);
}

} // namespace ark::android
