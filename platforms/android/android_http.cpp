#include "android_http.hpp"
#include "jni_utf8_string.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <unistd.h>

#include "ark/core/crypto.hpp"

namespace ark::android {
namespace {

class JniFrame {
public:
    explicit JniFrame(JavaVM* vm) : vm_(vm) {
        const jint status = vm_->GetEnv(reinterpret_cast<void**>(&env_), JNI_VERSION_1_6);
        if (status == JNI_EDETACHED) {
            attached_ = vm_->AttachCurrentThread(&env_, nullptr) == JNI_OK;
            if (!attached_) env_ = nullptr;
        } else if (status != JNI_OK) {
            env_ = nullptr;
        }
        if (env_) frame_ = env_->PushLocalFrame(64) == JNI_OK;
    }

    ~JniFrame() {
        if (env_ && env_->ExceptionCheck()) env_->ExceptionClear();
        if (frame_) env_->PopLocalFrame(nullptr);
        if (attached_) vm_->DetachCurrentThread();
    }

    [[nodiscard]] JNIEnv* env() const { return frame_ ? env_ : nullptr; }

private:
    JavaVM* vm_;
    JNIEnv* env_ = nullptr;
    bool attached_ = false;
    bool frame_ = false;
};

class CloseJavaResource {
public:
    CloseJavaResource(JNIEnv* env, jobject object, jmethodID close)
        : env_(env), object_(object), close_(close) {}

    ~CloseJavaResource() {
        if (env_->ExceptionCheck()) env_->ExceptionClear();
        env_->CallVoidMethod(object_, close_);
        if (env_->ExceptionCheck()) env_->ExceptionClear();
    }

private:
    JNIEnv* env_;
    jobject object_;
    jmethodID close_;
};

std::atomic<uint64_t> g_download_tmp_seq{1};

std::string jstring_to_utf8(JNIEnv* env, jstring js) {
    return jstring_to_std_utf8(env, js);
}

bool equals_ascii_ci(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[i]);
        const char la = (ca >= 'A' && ca <= 'Z') ? static_cast<char>(ca - 'A' + 'a') : static_cast<char>(ca);
        const char lb = (cb >= 'A' && cb <= 'Z') ? static_cast<char>(cb - 'A' + 'a') : static_cast<char>(cb);
        if (la != lb) return false;
    }
    return true;
}

std::string extract_origin(std::string_view url) {
    const size_t scheme = url.find("://");
    if (scheme == std::string_view::npos) return {};
    const size_t auth_end = url.find_first_of("/?#", scheme + 3);
    std::string out(url.substr(0, auth_end));
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
    });
    return out;
}

bool is_redirect_code(jint code) noexcept {
    return code == 301 || code == 302 || code == 303 || code == 307 || code == 308;
}

bool is_cancelled(const runtime::NetRequest& req) noexcept {
    return req.cancel_flag && req.cancel_flag->load(std::memory_order_acquire);
}

runtime::NetResponse make_err_response(int32_t status, std::string error) {
    runtime::NetResponse resp{};
    resp.status = status;
    resp.error = std::move(error);
    return resp;
}

runtime::NetResponse send_http(JavaVM* vm, const std::string& initial_url, const runtime::NetRequest& request) {
    if (is_cancelled(request)) {
        return make_err_response(0, "HTTP request cancelled");
    }

    JniFrame frame(vm);
    auto* env = frame.env();
    if (!env) return make_err_response(0, "Android HTTP runtime unavailable");
    const auto transport_error = make_err_response(0, "Android HTTP request failed");

    const auto url_type = env->FindClass("java/net/URL");
    if (!url_type) return transport_error;
    const auto connection_type = env->FindClass("java/net/HttpURLConnection");
    if (!connection_type) return transport_error;
    const auto input_type = env->FindClass("java/io/InputStream");
    if (!input_type) return transport_error;
    const auto output_type = env->FindClass("java/io/OutputStream");
    if (!output_type) return transport_error;

    const auto method = [env](jclass cls, const char* name, const char* signature) -> jmethodID {
        return env->ExceptionCheck() ? nullptr : env->GetMethodID(cls, name, signature);
    };
    const auto url_ctor = method(url_type, "<init>", "(Ljava/lang/String;)V");
    const auto url_rel_ctor = method(url_type, "<init>", "(Ljava/net/URL;Ljava/lang/String;)V");
    const auto url_to_ext = method(url_type, "toExternalForm", "()Ljava/lang/String;");
    const auto open = method(url_type, "openConnection", "()Ljava/net/URLConnection;");
    const auto disconnect = method(connection_type, "disconnect", "()V");
    const auto redirects = method(connection_type, "setInstanceFollowRedirects", "(Z)V");
    const auto connect_timeout = method(connection_type, "setConnectTimeout", "(I)V");
    const auto read_timeout = method(connection_type, "setReadTimeout", "(I)V");
    const auto caches = method(connection_type, "setUseCaches", "(Z)V");
    const auto set_method = method(connection_type, "setRequestMethod", "(Ljava/lang/String;)V");
    const auto set_prop = method(connection_type, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V");
    const auto set_output = method(connection_type, "setDoOutput", "(Z)V");
    const auto set_length = method(connection_type, "setFixedLengthStreamingMode", "(I)V");
    const auto output_stream = method(connection_type, "getOutputStream", "()Ljava/io/OutputStream;");
    const auto status = method(connection_type, "getResponseCode", "()I");
    const auto header_by_name = method(connection_type, "getHeaderField", "(Ljava/lang/String;)Ljava/lang/String;");
    const auto header_key_at = method(connection_type, "getHeaderFieldKey", "(I)Ljava/lang/String;");
    const auto header_val_at = method(connection_type, "getHeaderField", "(I)Ljava/lang/String;");
    const auto input_stream = method(connection_type, "getInputStream", "()Ljava/io/InputStream;");
    const auto error_stream = method(connection_type, "getErrorStream", "()Ljava/io/InputStream;");
    const auto read = method(input_type, "read", "([B)I");
    const auto close_input = method(input_type, "close", "()V");
    const auto write = method(output_type, "write", "([B)V");
    const auto close_output = method(output_type, "close", "()V");
    if (env->ExceptionCheck() || !close_output || !set_prop || !header_by_name) return transport_error;

    const jint conn_ms = static_cast<jint>(std::clamp<uint32_t>(
        request.connect_timeout_ms == 0 ? 10000u : request.connect_timeout_ms, 500u, 60000u));
    const jint read_ms = static_cast<jint>(std::clamp<uint32_t>(
        request.read_timeout_ms == 0 ? 30000u : request.read_timeout_ms, 500u, 120000u));
    const uint32_t total_ms = std::clamp<uint32_t>(
        request.total_timeout_ms == 0 ? 120000u : request.total_timeout_ms, 1u, runtime::NetService::kMaxTotalTimeoutMs);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(total_ms);

    const uint32_t max_hops = request.follow_redirects ? std::min<uint32_t>(request.max_redirects, 10u) : 0u;
    std::string current_url = initial_url;
    std::string current_method = request.method.empty() ? "GET" : request.method;
    bool send_body = !request.body.empty() &&
                     (current_method == "POST" || current_method == "PUT" ||
                      current_method == "PATCH" || current_method == "DELETE");
    bool strip_auth = false;
    const std::string initial_origin = extract_origin(initial_url);

    for (uint32_t hop = 0; hop <= max_hops; ++hop) {
        if (is_cancelled(request)) {
            return make_err_response(0, "HTTP request cancelled");
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return make_err_response(0, "HTTP request timed out");
        }
        if (env->PushLocalFrame(64) != JNI_OK) {
            return transport_error;
        }
        struct PopHopFrame {
            JNIEnv* env;
            ~PopHopFrame() {
                if (env->ExceptionCheck()) env->ExceptionClear();
                env->PopLocalFrame(nullptr);
            }
        } pop_hop{env};

        const auto url_string = new_jni_utf8_string(env, current_url);
        if (!url_string || env->ExceptionCheck()) return transport_error;
        const auto url_object = env->NewObject(url_type, url_ctor, url_string);
        if (!url_object || env->ExceptionCheck()) return transport_error;
        const auto connection = env->CallObjectMethod(url_object, open);
        if (!connection || env->ExceptionCheck() || !env->IsInstanceOf(connection, connection_type)) {
            return transport_error;
        }
        CloseJavaResource disconnect_on_return(env, connection, disconnect);

        const auto invoke = [env, connection](jmethodID fn, auto argument) {
            if (!env->ExceptionCheck()) env->CallVoidMethod(connection, fn, argument);
        };
        // Always disable automatic Java redirects so every hop is security-checked in C++.
        invoke(redirects, JNI_FALSE);
        invoke(connect_timeout, conn_ms);
        invoke(read_timeout, read_ms);
        invoke(caches, JNI_FALSE);
        if (env->ExceptionCheck()) return transport_error;

        const auto request_method = new_jni_utf8_string(env, current_method);
        if (!request_method || env->ExceptionCheck()) return transport_error;
        invoke(set_method, request_method);
        if (env->ExceptionCheck()) return transport_error;

        // Credentials are scoped to the original origin.
        for (const auto& [hk, hv] : request.headers) {
            if (strip_auth && !runtime::NetService::may_forward_header(hk)) continue;
            jstring jk = new_jni_utf8_string(env, hk);
            jstring jv = new_jni_utf8_string(env, hv);
            if (!jk || !jv || env->ExceptionCheck()) return transport_error;
            env->CallVoidMethod(connection, set_prop, jk, jv);
            env->DeleteLocalRef(jk);
            env->DeleteLocalRef(jv);
            if (env->ExceptionCheck()) return transport_error;
        }

        if (send_body) {
            const auto size = static_cast<jsize>(request.body.size());
            invoke(set_output, JNI_TRUE);
            invoke(set_length, size);
            if (env->ExceptionCheck()) return transport_error;
            const auto bytes = env->NewByteArray(size);
            if (!bytes || env->ExceptionCheck()) return transport_error;
            if (size > 0) {
                env->SetByteArrayRegion(bytes, 0, size, reinterpret_cast<const jbyte*>(request.body.data()));
                if (env->ExceptionCheck()) return transport_error;
            }
            const auto output = env->CallObjectMethod(connection, output_stream);
            if (!output || env->ExceptionCheck()) return transport_error;
            {
                CloseJavaResource close(env, output, close_output);
                env->CallVoidMethod(output, write, bytes);
                if (env->ExceptionCheck()) return transport_error;
            }
        }

        const jint code = env->CallIntMethod(connection, status);
        if (code < 100 || env->ExceptionCheck()) {
            auto error = transport_error;
            error.transient_error = true;
            return error;
        }

        // Handle HTTP 301/302/303/307/308 redirects safely.
        if (request.follow_redirects && is_redirect_code(code)) {
            if (hop == max_hops) {
                return make_err_response(code, "HTTP redirect limit exceeded");
            }
            jstring loc_key = env->NewStringUTF("Location");
            auto loc_val = static_cast<jstring>(env->CallObjectMethod(connection, header_by_name, loc_key));
            if (env->ExceptionCheck() || !loc_val) {
                return make_err_response(code, "HTTP redirect missing Location header");
            }
            const std::string raw_loc = jstring_to_utf8(env, loc_val);
            if (raw_loc.empty()) {
                return make_err_response(code, "HTTP redirect empty Location header");
            }
            jstring jraw_loc = new_jni_utf8_string(env, raw_loc);
            jobject resolved_url_obj = env->NewObject(url_type, url_rel_ctor, url_object, jraw_loc);
            if (!resolved_url_obj || env->ExceptionCheck()) {
                return make_err_response(code, "HTTP redirect Location URL invalid");
            }
            auto next_jstr = static_cast<jstring>(env->CallObjectMethod(resolved_url_obj, url_to_ext));
            if (!next_jstr || env->ExceptionCheck()) {
                return make_err_response(code, "HTTP redirect Location resolution failed");
            }
            const std::string next_url = jstring_to_utf8(env, next_jstr);
            if (!runtime::NetService::is_allowed_redirect(initial_url, next_url) ||
                (current_url.starts_with("https://") && !next_url.starts_with("https://"))) {
                return make_err_response(code, "HTTP redirect target blocked by security policy");
            }
            const auto next_origin = extract_origin(next_url);
            if (send_body && code != 303 && !((code == 301 || code == 302) && current_method == "POST") &&
                next_origin != extract_origin(current_url)) {
                return make_err_response(code, "Cross-origin redirect cannot replay request body");
            }
            strip_auth = strip_auth || next_origin != initial_origin;
            if (code == 303 || ((code == 301 || code == 302) && current_method == "POST")) {
                current_method = "GET";
                send_body = false;
            }
            current_url = next_url;
            continue;
        }

        runtime::NetResponse response{};
        response.status = code;
        response.final_url = current_url;

        // Collect response headers (capped at 64 entries) and Content-Length.
        int64_t content_length = -1;
        bool encoded = false;
        for (jint idx = 0; idx < 64; ++idx) {
            auto jval = static_cast<jstring>(env->CallObjectMethod(connection, header_val_at, idx));
            auto jkey = static_cast<jstring>(env->CallObjectMethod(connection, header_key_at, idx));
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
                break;
            }
            if (!jkey && !jval) break;
            if (jkey && jval) {
                std::string k = jstring_to_utf8(env, jkey);
                std::string v = jstring_to_utf8(env, jval);
                if (equals_ascii_ci(k, "Content-Encoding") && !equals_ascii_ci(v, "identity")) encoded = true;
                if (equals_ascii_ci(k, "Content-Length")) {
                    char* endp = nullptr;
                    const long long parsed = std::strtoll(v.c_str(), &endp, 10);
                    if (endp && endp != v.c_str() && parsed >= 0) {
                        content_length = static_cast<int64_t>(parsed);
                    }
                }
                response.headers.emplace_back(std::move(k), std::move(v));
            }
            if (jkey) env->DeleteLocalRef(jkey);
            if (jval) env->DeleteLocalRef(jval);
        }

        if (encoded) content_length = -1;
        if (current_method == "HEAD") {
            return response;
        }

        const auto input = env->CallObjectMethod(connection, code >= 400 ? error_stream : input_stream);
        if (env->ExceptionCheck()) {
            response.error = "Android HTTP response body unavailable";
            return response;
        }
        if (!input) {
            if (!request.download_path.empty() && code >= 200 && code < 300)
                response.error = "Android HTTP download stream unavailable";
            return response;
        }
        CloseJavaResource close(env, input, close_input);

        const bool streaming_to_disk = !request.download_path.empty() && code >= 200 && code < 300;
        const size_t chunk_cap = streaming_to_disk ? 65536u : 16384u;
        std::string chunk(chunk_cap, '\0');
        const auto bytes = env->NewByteArray(static_cast<jsize>(chunk_cap));
        if (!bytes || env->ExceptionCheck()) return transport_error;

        std::filesystem::path dst_path;
        std::filesystem::path tmp_path;
        std::ofstream ofs;
        core::crypto::Sha256 sha;
        if (streaming_to_disk) {
            if (content_length > static_cast<int64_t>(runtime::NetService::download_limit(request.max_body_bytes))) {
                response.error = "HTTP download exceeds size limit";
                return response;
            }
            dst_path = std::filesystem::path(request.download_path);
            const uint64_t seq = g_download_tmp_seq.fetch_add(1, std::memory_order_relaxed);
            tmp_path = std::filesystem::path(
                request.download_path + ".ark_tmp." + std::to_string(static_cast<long long>(getpid())) +
                "." + std::to_string(seq));
            std::error_code ec;
            if (dst_path.has_parent_path()) {
                std::filesystem::create_directories(dst_path.parent_path(), ec);
            }
            ofs.open(tmp_path, std::ios::binary | std::ios::trunc);
            if (!ofs.is_open()) {
                response.error = "Failed to open temporary download file";
                return response;
            }
        }

        const size_t mem_limit = std::clamp<size_t>(
            request.max_body_bytes == 0 || !request.download_path.empty() ? runtime::NetService::kMaxBodyBytes : request.max_body_bytes,
            1u, 64u << 20);
        const uint64_t disk_limit = runtime::NetService::download_limit(request.max_body_bytes);

        auto last_progress_tp = std::chrono::steady_clock::now();
        uint64_t last_progress_bytes = 0;

        auto cleanup_tmp = [&]() {
            if (streaming_to_disk) {
                if (ofs.is_open()) ofs.close();
                std::error_code ec;
                std::filesystem::remove(tmp_path, ec);
            }
        };

        auto abort_connection = [&]() {
            if (env->ExceptionCheck()) env->ExceptionClear();
            env->CallVoidMethod(connection, disconnect);
            if (env->ExceptionCheck()) env->ExceptionClear();
        };

        for (;;) {
            if (is_cancelled(request)) {
                abort_connection();
                cleanup_tmp();
                response.error = "HTTP request cancelled";
                return response;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                abort_connection();
                cleanup_tmp();
                response.error = "HTTP response timed out";
                return response;
            }
            const jint read_count = env->CallIntMethod(input, read, bytes);
            if (env->ExceptionCheck()) {
                cleanup_tmp();
                response.error = "Android HTTP response read failed";
                response.transient_error = true;
                return response;
            }
            if (read_count < 0) break;
            if (read_count == 0) continue;
            const auto count = static_cast<size_t>(read_count);
            if (count > chunk_cap) {
                cleanup_tmp();
                response.error = "Android HTTP invalid chunk size";
                return response;
            }
            env->GetByteArrayRegion(bytes, 0, read_count, reinterpret_cast<jbyte*>(chunk.data()));
            if (env->ExceptionCheck()) {
                cleanup_tmp();
                return transport_error;
            }

            if (streaming_to_disk) {
                if (response.bytes_received + count > disk_limit) {
                    cleanup_tmp();
                    response.error = "HTTP download exceeds size limit";
                    return response;
                }
                ofs.write(chunk.data(), static_cast<std::streamsize>(count));
                if (!ofs.good()) {
                    cleanup_tmp();
                    response.error = "Failed writing downloaded bytes to disk";
                    return response;
                }
                sha.update(reinterpret_cast<const uint8_t*>(chunk.data()), count);
            } else {
                if (count > mem_limit - response.body.size()) {
                    response.error = "HTTP response exceeds body size limit";
                    return response;
                }
                response.body.append(chunk.data(), count);
            }

            response.bytes_received += count;
            if (request.on_progress) {
                const auto now = std::chrono::steady_clock::now();
                if ((response.bytes_received - last_progress_bytes) >= 65536u ||
                    (now - last_progress_tp) >= std::chrono::milliseconds(50)) {
                    last_progress_bytes = response.bytes_received;
                    last_progress_tp = now;
                    request.on_progress(response.bytes_received, content_length);
                }
            }
        }

        if (streaming_to_disk) {
            ofs.flush();
            const bool good = ofs.good();
            ofs.close();
            if (!good || ofs.fail()) {
                cleanup_tmp();
                response.error = "Failed flushing downloaded file";
                return response;
            }
            response.sha256 = sha.final_hex();
            if (!request.expected_sha256.empty() &&
                !equals_ascii_ci(response.sha256, request.expected_sha256)) {
                cleanup_tmp();
                response.error = "Downloaded file SHA-256 verification failed";
                return response;
            }
            std::error_code ec;
            // POSIX rename(2) atomically replaces an existing destination file without a gap.
            std::filesystem::rename(tmp_path, dst_path, ec);
            if (ec) {
                cleanup_tmp();
                response.error = "Failed finalizing downloaded file: " + ec.message();
                return response;
            }
            response.downloaded_path = dst_path.generic_string();
        }

        if (request.on_progress) {
            request.on_progress(response.bytes_received, content_length);
        }
        return response;
    }

    return make_err_response(0, "HTTP redirect limit exceeded");
}

} // namespace

runtime::NetService::Transport make_http_transport(JavaVM* vm) {
    return [vm](const std::string& url, const runtime::NetRequest& request) {
        return send_http(vm, url, request);
    };
}

runtime::NetCredentialStore make_android_credential_store(JavaVM* vm) {
    return [vm](const std::string& key, const std::string& op, const std::string& value) -> runtime::NetResponse {
        const auto unavailable = make_err_response(0, "credential_store_unavailable");
        if (!vm) return unavailable;
        JniFrame frame(vm);
        auto* env = frame.env();
        if (!env) return unavailable;
        // An attached native worker has the boot class loader. Resolve the
        // bridge through the application, as it lives in the app's secondary dex.
        const auto thread = env->FindClass("android/app/ActivityThread");
        if (!thread || env->ExceptionCheck()) return unavailable;
        const auto current = env->GetStaticMethodID(thread, "currentApplication", "()Landroid/app/Application;");
        if (!current || env->ExceptionCheck()) return unavailable;
        const auto app = env->CallStaticObjectMethod(thread, current);
        if (!app || env->ExceptionCheck()) return unavailable;
        const auto app_class = env->GetObjectClass(app);
        if (!app_class || env->ExceptionCheck()) return unavailable;
        const auto get_loader = env->GetMethodID(app_class, "getClassLoader", "()Ljava/lang/ClassLoader;");
        if (!get_loader || env->ExceptionCheck()) return unavailable;
        const auto loader = env->CallObjectMethod(app, get_loader);
        if (!loader || env->ExceptionCheck()) return unavailable;
        const auto loader_class = env->GetObjectClass(loader);
        if (!loader_class || env->ExceptionCheck()) return unavailable;
        const auto load = env->GetMethodID(loader_class, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        if (!load || env->ExceptionCheck()) return unavailable;
        const auto name = env->NewStringUTF("org.arkmodloader.bridge.ArkNetCredentials");
        if (!name || env->ExceptionCheck()) return unavailable;
        const auto cls = static_cast<jclass>(env->CallObjectMethod(loader, load, name));
        if (!cls || env->ExceptionCheck()) return unavailable;
        const auto access = env->GetStaticMethodID(cls, "access",
            "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;[B)[B");
        if (!access || env->ExceptionCheck()) return unavailable;
        const auto scope = env->NewStringUTF(key.c_str());
        if (!scope || env->ExceptionCheck()) return unavailable;
        const auto operation = env->NewStringUTF(op.c_str());
        if (!operation || env->ExceptionCheck()) return unavailable;
        const auto bytes = env->NewByteArray(static_cast<jsize>(value.size()));
        if (!bytes || env->ExceptionCheck()) return unavailable;
        if (!value.empty()) {
            env->SetByteArrayRegion(bytes, 0, static_cast<jsize>(value.size()),
                                    reinterpret_cast<const jbyte*>(value.data()));
            if (env->ExceptionCheck()) return unavailable;
        }
        auto result = static_cast<jbyteArray>(env->CallStaticObjectMethod(cls, access, app, scope, operation, bytes));
        if (env->ExceptionCheck()) return make_err_response(0, "credential_store_failed");
        if (!result) return make_err_response(404, {});
        runtime::NetResponse response{};
        response.status = op == "load" ? 200 : 204;
        const auto len = env->GetArrayLength(result);
        if (env->ExceptionCheck() || len < 0 || static_cast<size_t>(len) > runtime::kMaxCredentialBytes)
            return unavailable;
        if (len > 0) {
            response.body.resize(static_cast<size_t>(len));
            env->GetByteArrayRegion(result, 0, len, reinterpret_cast<jbyte*>(response.body.data()));
            if (env->ExceptionCheck()) return unavailable;
        }
        return response;
    };
}

} // namespace ark::android
