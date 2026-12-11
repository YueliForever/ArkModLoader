/**
 * Standalone First-Party Community Self-Updater Extension (`ark.updater`).
 *
 * Compiles strictly against `sdk/c_api/` ONLY (zero `core/`, `runtime/`, `bindings/`, or `lua.h`).
 * Implements:
 *  - Fail-Closed Ed25519 manifest signature verification (`ARK-RELEASE-MANIFEST-V1\n` domain)
 *  - Anti-downgrade enforcement & official *.lowiro.com domain isolation
 *  - Optional community mirror URL rewriting (e.g. GitHub Release mirrors)
 *  - L1 hot updates: signed `profile_amod` & `mod_amod` packages without repacking
 *  - L2 native updates: incremental download -> on-device Android 16KB-aligned v2 APK repack/install
 *    or iOS unsigned IPA repack + Share Sheet / SideStore / AltStore / TrollStore handoff
 */

#include "updater_engine.hpp"

#include <charconv>
#include <memory>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <utility>

namespace ark_updater_ext {
namespace {

namespace fs = std::filesystem;

constexpr const char* kModId = "ark.updater";
constexpr const char* kStorageBucket = "ark.updater";
constexpr std::string_view kManifestSigDomain = "ARK-RELEASE-MANIFEST-V1\n";
constexpr uint32_t kMaxArtifactDownloadBytes = 128u << 20;

ark::sdk::ExtensionCallGate<StandaloneUpdaterExtension> g_ext;
std::unique_ptr<StandaloneUpdaterExtension> g_owned_extension;

void copy_cstr(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

/* ==================== Self-Contained Minimal Strict JSON Parser (SDK-Only) ==================== */

struct MiniJson {
    enum class Type { Null, Bool, Int, Str, Arr, Obj };
    struct Entry;

    Type type = Type::Null;
    bool bval = false;
    int64_t ival = 0;
    std::string sval;
    std::vector<MiniJson> arr;
    std::vector<Entry> obj;

    MiniJson();
    MiniJson(const MiniJson&);
    MiniJson(MiniJson&&) noexcept;
    MiniJson& operator=(const MiniJson&);
    MiniJson& operator=(MiniJson&&) noexcept;
    ~MiniJson();

    const MiniJson* find(std::string_view key) const noexcept;

    std::string as_str(std::string_view def = {}) const {
        return type == Type::Str ? sval : std::string(def);
    }

    uint64_t as_u64(uint64_t def = 0) const noexcept {
        return (type == Type::Int && ival >= 0) ? static_cast<uint64_t>(ival) : def;
    }
};

struct MiniJson::Entry {
    std::string key;
    MiniJson value;
};

inline MiniJson::MiniJson() = default;
inline MiniJson::MiniJson(const MiniJson&) = default;
inline MiniJson::MiniJson(MiniJson&&) noexcept = default;
inline MiniJson& MiniJson::operator=(const MiniJson&) = default;
inline MiniJson& MiniJson::operator=(MiniJson&&) noexcept = default;
inline MiniJson::~MiniJson() = default;

inline const MiniJson* MiniJson::find(std::string_view key) const noexcept {
    if (type != Type::Obj) return nullptr;
    for (const auto& entry : obj) {
        if (entry.key == key) return &entry.value;
    }
    return nullptr;
}

class MiniJsonParser {
public:
    explicit MiniJsonParser(std::string_view src) : s_(src) {}

    bool parse(MiniJson& out) {
        skip_ws();
        if (!parse_val(out, 0)) return false;
        skip_ws();
        return p_ == s_.size();
    }

private:
    void skip_ws() {
        while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\t' || s_[p_] == '\r' || s_[p_] == '\n')) ++p_;
    }

    bool parse_val(MiniJson& out, int depth) {
        if (depth > 32) return false;
        skip_ws();
        if (p_ >= s_.size()) return false;
        const char c = s_[p_];
        if (c == '{') return parse_obj(out, depth + 1);
        if (c == '[') return parse_arr(out, depth + 1);
        if (c == '"') {
            out.type = MiniJson::Type::Str;
            return parse_str(out.sval);
        }
        if (c == 't' && s_.substr(p_).starts_with("true")) {
            p_ += 4;
            out.type = MiniJson::Type::Bool;
            out.bval = true;
            return true;
        }
        if (c == 'f' && s_.substr(p_).starts_with("false")) {
            p_ += 5;
            out.type = MiniJson::Type::Bool;
            out.bval = false;
            return true;
        }
        if (c == 'n' && s_.substr(p_).starts_with("null")) {
            p_ += 4;
            out.type = MiniJson::Type::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) return parse_num(out);
        return false;
    }

    bool parse_str(std::string& out) {
        if (p_ >= s_.size() || s_[p_] != '"') return false;
        ++p_;
        out.clear();
        while (p_ < s_.size()) {
            char c = s_[p_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (p_ >= s_.size()) return false;
                char e = s_[p_++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (p_ + 4 > s_.size()) return false;
                        uint32_t cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = s_[p_++];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(10 + h - 'a');
                            else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(10 + h - 'A');
                            else return false;
                        }
                        if (cp < 0x80u) {
                            out.push_back(static_cast<char>(cp));
                        } else if (cp < 0x800u) {
                            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                        } else {
                            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                        }
                        break;
                    }
                    default: return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parse_num(MiniJson& out) {
        size_t start = p_;
        if (s_[p_] == '-') ++p_;
        if (p_ >= s_.size() || s_[p_] < '0' || s_[p_] > '9') return false;
        while (p_ < s_.size() && s_[p_] >= '0' && s_[p_] <= '9') ++p_;
        bool is_float = false;
        if (p_ < s_.size() && s_[p_] == '.') {
            is_float = true;
            ++p_;
            while (p_ < s_.size() && s_[p_] >= '0' && s_[p_] <= '9') ++p_;
        }
        if (p_ < s_.size() && (s_[p_] == 'e' || s_[p_] == 'E')) {
            is_float = true;
            ++p_;
            if (p_ < s_.size() && (s_[p_] == '+' || s_[p_] == '-')) ++p_;
            while (p_ < s_.size() && s_[p_] >= '0' && s_[p_] <= '9') ++p_;
        }
        const std::string token(s_.substr(start, p_ - start));
        out.type = MiniJson::Type::Int;
        out.ival = is_float ? static_cast<int64_t>(std::strtod(token.c_str(), nullptr))
                            : std::strtoll(token.c_str(), nullptr, 10);
        return true;
    }

    bool parse_arr(MiniJson& out, int depth) {
        ++p_;
        out.type = MiniJson::Type::Arr;
        skip_ws();
        if (p_ < s_.size() && s_[p_] == ']') {
            ++p_;
            return true;
        }
        for (;;) {
            MiniJson elem;
            if (!parse_val(elem, depth)) return false;
            out.arr.push_back(std::move(elem));
            skip_ws();
            if (p_ >= s_.size()) return false;
            if (s_[p_] == ']') { ++p_; return true; }
            if (s_[p_] != ',') return false;
            ++p_;
        }
    }

    bool parse_obj(MiniJson& out, int depth) {
        ++p_;
        out.type = MiniJson::Type::Obj;
        skip_ws();
        if (p_ < s_.size() && s_[p_] == '}') {
            ++p_;
            return true;
        }
        for (;;) {
            skip_ws();
            std::string key;
            if (!parse_str(key)) return false;
            skip_ws();
            if (p_ >= s_.size() || s_[p_] != ':') return false;
            ++p_;
            MiniJson val;
            if (!parse_val(val, depth)) return false;
            out.obj.push_back(MiniJson::Entry{std::move(key), std::move(val)});
            skip_ws();
            if (p_ >= s_.size()) return false;
            if (s_[p_] == '}') { ++p_; return true; }
            if (s_[p_] != ',') return false;
            ++p_;
        }
    }

    std::string_view s_;
    size_t p_ = 0;
};

bool is_hex_of_len(std::string_view s, size_t expected_len) noexcept {
    if (s.size() != expected_len) return false;
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    }
    return true;
}

std::string trim_ws(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return std::string(s);
}

std::string sanitize_filename(std::string_view id) {
    std::string out;
    for (char c : id) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    while (!out.empty() && out.back() == '.') out.pop_back();
    return out.empty() ? "artifact" : out;
}

std::string artifact_filename(std::string_view id) {
    uint64_t hash = 14695981039346656037ull;
    for (const auto ch : id) {
        hash ^= static_cast<unsigned char>(ch);
        hash *= 1099511628211ull;
    }
    std::string name = sanitize_filename(id);
    if (name.size() > 120) name.resize(120);
    return name + "-" + std::to_string(hash);
}

bool is_hotfix_layer(std::string_view layer) noexcept {
    return layer == "profile_amod" || layer == "mod_amod";
}

/* C-ABI trampolines */
bool capi_get_status(ArkUpdaterStatus* out_status) {
    auto ext = g_ext.acquire();
    if (!ext || !out_status) return false;
    *out_status = ext->status_snapshot();
    return true;
}

bool capi_configure(const char* manifest_url, const char* pubkey_hex,
                    const char* mirror_url, const char* ios_handoff,
                    char* out_err, size_t out_err_cap) {
    auto ext = g_ext.acquire();
    if (!ext) {
        copy_cstr(out_err, out_err_cap, "Updater extension unavailable");
        return false;
    }
    std::string err;
    const bool ok = ext->configure(
        manifest_url ? manifest_url : "",
        pubkey_hex ? pubkey_hex : "",
        mirror_url ? mirror_url : "",
        ios_handoff ? ios_handoff : "",
        &err);
    if (!ok) copy_cstr(out_err, out_err_cap, err);
    return ok;
}

bool capi_configure_android_signing(const char* ks_path, const char* alias,
                                    const char* pass, bool skip_sign,
                                    char* out_err, size_t out_err_cap) {
    auto ext = g_ext.acquire();
    if (!ext) {
        copy_cstr(out_err, out_err_cap, "Updater extension unavailable");
        return false;
    }
    std::string err;
    const bool ok = ext->configure_android_signing(
        ks_path ? ks_path : "", alias ? alias : "", pass ? pass : "", skip_sign, &err);
    if (!ok) copy_cstr(out_err, out_err_cap, err);
    return ok;
}

bool capi_check_for_updates(char* out_err, size_t out_err_cap) {
    auto ext = g_ext.acquire();
    if (!ext) {
        copy_cstr(out_err, out_err_cap, "Updater extension unavailable");
        return false;
    }
    std::string err;
    const bool ok = ext->check_for_updates(&err);
    if (!ok) copy_cstr(out_err, out_err_cap, err);
    return ok;
}

bool capi_verify_manifest_blob(const char* json, size_t len, const char* sig_hex,
                               char* out_err, size_t out_err_cap) {
    auto ext = g_ext.acquire();
    if (!ext || !json || !sig_hex) {
        copy_cstr(out_err, out_err_cap, "Invalid manifest or signature");
        return false;
    }
    std::string err;
    const bool ok = ext->verify_manifest_blob(std::string_view(json, len), sig_hex, &err);
    if (!ok) copy_cstr(out_err, out_err_cap, err);
    return ok;
}

bool capi_apply_update(bool allow_downgrade, char* out_err, size_t out_err_cap) {
    auto ext = g_ext.acquire();
    if (!ext) {
        copy_cstr(out_err, out_err_cap, "Updater extension unavailable");
        return false;
    }
    std::string err;
    const bool ok = ext->apply_update(allow_downgrade, &err);
    if (!ok) copy_cstr(out_err, out_err_cap, err);
    return ok;
}

uint32_t capi_cleanup_temp_packages() {
    auto ext = g_ext.acquire();
    return ext ? ext->cleanup_temp_packages() : 0u;
}

} // namespace

ark::sdk::ExtensionCallGate<StandaloneUpdaterExtension>::Lease active_extension() noexcept {
    return g_ext.acquire();
}

StandaloneUpdaterExtension::~StandaloneUpdaterExtension() {
    shutdown();
}

uint32_t StandaloneUpdaterExtension::parse_loader_version_code(std::string_view ver) noexcept {
    uint32_t parts[3] = {0, 0, 0};
    int idx = 0;
    for (char c : ver) {
        if (c >= '0' && c <= '9') {
            parts[idx] = parts[idx] * 10u + static_cast<uint32_t>(c - '0');
        } else if (c == '.' && idx < 2) {
            ++idx;
        } else {
            break;
        }
    }
    return parts[0] * 10000u + parts[1] * 100u + parts[2];
}

bool StandaloneUpdaterExtension::is_allowed_http_url(std::string_view url) noexcept {
    if (url.empty()) return true;
    const bool secure = url.starts_with("https://");
    if (!secure && !url.starts_with("http://")) return false;
    const auto rest = url.substr(secure ? 8 : 7);
    const auto authority = rest.substr(0, rest.find_first_of("/?#"));
    if (authority.empty() || authority.find_first_of("@\\\r\n\t ") != std::string_view::npos) return false;
    if (secure) return true;
    const auto port_start = authority.find(':');
    const auto host = authority.substr(0, port_start);
    if (host != "127.0.0.1" && host != "localhost") return false;
    if (port_start == std::string_view::npos) return true;
    const auto port = authority.substr(port_start + 1);
    unsigned number = 0;
    const auto result = std::from_chars(port.data(), port.data() + port.size(), number);
    return result.ec == std::errc{} && result.ptr == port.data() + port.size() && number > 0 && number <= 65535;
}

std::string StandaloneUpdaterExtension::json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c >= 0x20u) out.push_back(static_cast<char>(c));
                break;
        }
    }
    return out;
}

bool StandaloneUpdaterExtension::initialize(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!ctx || !host || !ARK_API_HAS_FIELD(host, ArkHostAPI, import_mod_api)) return false;
    const char* dir = host->get_mod_data_dir ? host->get_mod_data_dir(ctx) : nullptr;
    if (!dir || !dir[0]) return false;
    ctx_ = ctx;
    host_ = host;

    ArkModApiExport exp{};
    if (host->import_mod_api("ark", "lua_bridge", ARK_HOST_LUA_BRIDGE_API_VERSION, &exp) &&
        exp.api_table && exp.struct_size >= sizeof(ArkHostLuaBridgeAPI)) {
        lua_bridge_ = static_cast<const ArkHostLuaBridgeAPI*>(exp.api_table);
    }
    exp = {};
    if (host->import_mod_api("ark", "platform_bridge", ARK_PLATFORM_BRIDGE_API_VERSION, &exp) &&
        exp.api_table) {
        platform_ = static_cast<const ArkPlatformBridgeAPI*>(exp.api_table);
    }
    exp = {};
    if (host->import_mod_api("ark", "net", ARK_NET_API_VERSION, &exp) &&
        exp.api_table && exp.struct_size >= sizeof(ArkNetAPI)) {
        net_ = static_cast<const ArkNetAPI*>(exp.api_table);
    }
    exp = {};
    if (host->import_mod_api("ark", "runtime_services", ARK_RUNTIME_SERVICES_API_VERSION, &exp) &&
        exp.api_table) {
        services_ = static_cast<const ArkRuntimeServicesAPI*>(exp.api_table);
    }

    data_dir_ = fs::path(dir);
    std::error_code ec;
    fs::create_directories(data_dir_ / "staging", ec);
    fs::create_directories(data_dir_ / "exports", ec);

#ifdef ARK_LOADER_VERSION
    current_version_ = ARK_LOADER_VERSION;
#else
    current_version_ = "1.3.1-alpha";
#endif
    current_version_code_ = parse_loader_version_code(current_version_);
    if (platform_ && ARK_API_HAS_FIELD(platform_, ArkPlatformBridgeAPI, get_host_app_info)) {
        (void)platform_->get_host_app_info(&host_info_);
    }
    if (services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, manager_get_crash_status)) {
        ArkCrashStatusSnapshot cg{};
        if (services_->manager_get_crash_status(&cg)) {
            safe_mode_ = (cg.safe_mode != 0);
        }
    }

    g_ext.publish(this);
    load_persisted_config();
    // Clean up temporary 1.2GB APK/IPA archives left over from previous completed updates
    (void)cleanup_temp_packages();
    register_mod_settings();

    static const ArkUpdaterAPI api{
        ARK_UPDATER_API_VERSION,
        sizeof(ArkUpdaterAPI),
        &capi_get_status,
        &capi_configure,
        &capi_configure_android_signing,
        &capi_check_for_updates,
        &capi_verify_manifest_blob,
        &capi_apply_update,
        &capi_cleanup_temp_packages,
    };

    if (host->export_mod_api) {
        api_exported_ = host->export_mod_api(ctx, ARK_UPDATER_API_NAME,
                                             ARK_UPDATER_API_VERSION, &api, sizeof(api));
    }
    if (lua_bridge_) {
        lua_registered_ = register_updater_lua_namespace(ctx, lua_bridge_);
    }
    if (host->log) {
        host->log(ARK_LOG_INFO, kModId, "First-party Community Self-Updater active");
    }
    return true;
}

void StandaloneUpdaterExtension::shutdown() {
    if (!ctx_) return;
    if (net_ && net_->unregister_mod) {
        net_->unregister_mod(kModId);
    }
    if (platform_ && platform_->unregister_mod) {
        platform_->unregister_mod(kModId);
    }
    if (services_ && services_->settings_mod_clear_items) {
        services_->settings_mod_clear_items(kModId, "updater", nullptr);
    }
    if (lua_registered_ && lua_bridge_) {
        unregister_updater_lua_namespace(ctx_, lua_bridge_);
        lua_registered_ = false;
    }
    if (api_exported_ && host_ && host_->unexport_mod_api) {
        host_->unexport_mod_api(ctx_, ARK_UPDATER_API_NAME);
        api_exported_ = false;
    }
    ctx_ = nullptr;
    host_ = nullptr;
    lua_bridge_ = nullptr;
    platform_ = nullptr;
    net_ = nullptr;
    services_ = nullptr;
}

void StandaloneUpdaterExtension::load_persisted_config() {
    if (!services_ || !services_->storage_get_string) return;
    char buf[512]{};
    size_t len = 0;
    if (services_->storage_get_string(kStorageBucket, "installed_hotfix", buf, sizeof(buf), &len) && len < sizeof(buf)) {
        const std::string_view record(buf, len);
        const auto first = record.find('\n');
        const auto second = first == std::string_view::npos ? first : record.find('\n', first + 1);
        uint32_t code = 0;
        if (second != std::string_view::npos && first + 1 < second && second + 1 < record.size()) {
            const auto result = std::from_chars(record.data(), record.data() + first, code);
            if (result.ec == std::errc{} && result.ptr == record.data() + first && code != 0) {
                installed_hotfix_code_ = code;
                installed_hotfix_channel_ = record.substr(first + 1, second - first - 1);
                if (code > current_version_code_) {
                    current_version_code_ = code;
                    current_version_ = record.substr(second + 1);
                }
            }
        }
    }
    if (services_->storage_get_string(kStorageBucket, "manifest_url", buf, sizeof(buf), &len) && len > 0) {
        manifest_url_.assign(buf, len);
    }
    if (services_->storage_get_string(kStorageBucket, "public_key_hex", buf, sizeof(buf), &len) && len > 0) {
        public_key_hex_.assign(buf, len);
    }
    if (services_->storage_get_string(kStorageBucket, "mirror_url", buf, sizeof(buf), &len) && len > 0) {
        mirror_url_.assign(buf, len);
    }
    if (services_->storage_get_string(kStorageBucket, "ios_handoff", buf, sizeof(buf), &len) && len > 0) {
        ios_handoff_.assign(buf, len);
    }
    if (services_->storage_get_string(kStorageBucket, "android_keystore_path", buf, sizeof(buf), &len) && len > 0) {
        android_keystore_path_.assign(buf, len);
    }
    if (services_->storage_get_string(kStorageBucket, "android_keystore_alias", buf, sizeof(buf), &len) && len > 0) {
        android_keystore_alias_.assign(buf, len);
    }
    bool skip = false;
    if (services_->storage_get_bool && services_->storage_get_bool(kStorageBucket, "android_skip_sign", &skip)) {
        android_skip_sign_ = skip;
    }
}

void StandaloneUpdaterExtension::save_persisted_config() {
    if (!services_ || !services_->storage_set_string) return;
    services_->storage_set_string(kStorageBucket, "manifest_url", manifest_url_.c_str());
    services_->storage_set_string(kStorageBucket, "public_key_hex", public_key_hex_.c_str());
    services_->storage_set_string(kStorageBucket, "mirror_url", mirror_url_.c_str());
    services_->storage_set_string(kStorageBucket, "ios_handoff", ios_handoff_.c_str());
    services_->storage_set_string(kStorageBucket, "android_keystore_path", android_keystore_path_.c_str());
    services_->storage_set_string(kStorageBucket, "android_keystore_alias", android_keystore_alias_.c_str());
    if (services_->storage_set_bool) {
        services_->storage_set_bool(kStorageBucket, "android_skip_sign", android_skip_sign_);
    }
    if (services_->storage_save) {
        services_->storage_save(kStorageBucket);
    }
}

void StandaloneUpdaterExtension::register_mod_settings() {
    if (!services_ || !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, settings_mod_register_category)) {
        return;
    }
    services_->settings_mod_register_category(kModId, "updater", "软件更新", 20);
    services_->settings_mod_register_action(
        kModId, "check_updates", "updater", "检查更新",
        "从开源社区发布源拉取并验证 Ed25519 签名版本清单。",
        "检查更新", nullptr,
        [](void* ud) {
            auto self = g_ext.acquire_callback(ud);
            if (!self) return;
            std::string err;
            const bool ok = self->check_for_updates(&err);
            if (self->platform_ && self->platform_->show_toast) {
                self->platform_->show_toast(ok ? "正在拉取并验证版本清单..." : err.c_str(), 1);
            }
        },
g_ext.callback_token());
    services_->settings_mod_register_action(
        kModId, "apply_update", "updater", "下载并更新",
        "增量下载校验通过的组件，并执行免重打包热更新或本机重打包更新。",
        "开始更新", nullptr,
        [](void* ud) {
            auto self = g_ext.acquire_callback(ud);
            if (!self) return;
            std::string err;
            const bool ok = self->apply_update(false, &err);
            if (self->platform_ && self->platform_->show_alert && !ok) {
                self->platform_->show_alert(kModId, "更新提示", err.c_str(), "确定", nullptr, nullptr);
            } else if (self->platform_ && self->platform_->show_toast && ok) {
                self->platform_->show_toast("已开始下载并应用更新...", 1);
            }
        },
g_ext.callback_token());
    services_->settings_mod_register_action(
        kModId, "view_status", "updater", "更新状态",
        "查看当前版本、可用更新、进度及最近导出路径。",
        "查看", nullptr,
        [](void* ud) {
            auto self = g_ext.acquire_callback(ud);
            if (!self || !self->platform_ || !self->platform_->show_alert) return;
            const auto st = self->status_snapshot();
            std::ostringstream oss;
            oss << "平台: " << st.platform << "\n"
                << "当前版本: " << st.current_version << " (" << st.current_version_code << ")\n"
                << "最新版本: " << (st.available_version[0] ? st.available_version : "未检查")
                << " (" << st.available_version_code << ")\n"
                << "状态: " << st.state << " (" << st.progress_percent << "%)\n"
                << "说明: " << st.last_message;
            if (st.last_output_path[0]) oss << "\n输出: " << st.last_output_path;
            self->platform_->show_alert(kModId, "更新状态", oss.str().c_str(), "确定", nullptr, nullptr);
        },
g_ext.callback_token());
    services_->settings_mod_register_action(
        kModId, "cleanup_tmp", "updater", "清理更新缓存",
        "删除本机重打包遗留的临时 APK / IPA 安装包以释放空间。",
        "清理", nullptr,
        [](void* ud) {
            auto self = g_ext.acquire_callback(ud);
            if (!self) return;
            const uint32_t n = self->cleanup_temp_packages();
            if (self->platform_ && self->platform_->show_toast) {
                const std::string msg = "已清理 " + std::to_string(n) + " 个临时更新文件";
                self->platform_->show_toast(msg.c_str(), 0);
            }
        },
g_ext.callback_token());
    services_->settings_mod_register_text(
        kModId, "manifest_url", "updater", "发布清单 URL",
        "填写 release-manifest.json 的 HTTPS 地址（如 GitHub Releases）。",
        manifest_url_.c_str(), "https://github.com/.../release-manifest.json", true, nullptr,
        [](const char* txt, void* ud) {
            auto self = g_ext.acquire_callback(ud);
            if (!self) return;
            std::string pk, mir, ho, err;
            {
                std::lock_guard lock(self->mutex_);
                pk = self->public_key_hex_;
                mir = self->mirror_url_;
                ho = self->ios_handoff_;
            }
            const bool ok = self->configure(txt ? txt : "", pk, mir, ho, &err);
            if (self->platform_ && self->platform_->show_toast) {
                self->platform_->show_toast(ok ? "已保存发布清单地址" : err.c_str(), ok ? 0 : 1);
            }
        },
g_ext.callback_token());
    services_->settings_mod_register_text(
        kModId, "pubkey_hex", "updater", "发布者 Ed25519 公钥",
        "64 位十六进制 Ed25519 公钥，用于强制验签防止镜像投毒。",
        public_key_hex_.c_str(), "64-hex Ed25519 public key", true, nullptr,
        [](const char* txt, void* ud) {
            auto self = g_ext.acquire_callback(ud);
            if (!self) return;
            std::string mu, mir, ho, err;
            {
                std::lock_guard lock(self->mutex_);
                mu = self->manifest_url_;
                mir = self->mirror_url_;
                ho = self->ios_handoff_;
            }
            const bool ok = self->configure(mu, txt ? txt : "", mir, ho, &err);
            if (self->platform_ && self->platform_->show_toast) {
                self->platform_->show_toast(ok ? "已保存发布者 Ed25519 公钥" : err.c_str(), ok ? 0 : 1);
            }
        },
g_ext.callback_token());
    services_->settings_mod_register_text(
        kModId, "mirror_url", "updater", "镜像前缀（可选）",
        "国内加速镜像前缀，留空直连原链接（所有文件仍严格校验 Ed25519 与 SHA-256）。",
        mirror_url_.c_str(), "https://mirror.example.org/", true, nullptr,
        [](const char* txt, void* ud) {
            auto self = g_ext.acquire_callback(ud);
            if (!self) return;
            std::string mu, pk, ho, err;
            {
                std::lock_guard lock(self->mutex_);
                mu = self->manifest_url_;
                pk = self->public_key_hex_;
                ho = self->ios_handoff_;
            }
            const bool ok = self->configure(mu, pk, txt ? txt : "", ho, &err);
            if (self->platform_ && self->platform_->show_toast) {
                self->platform_->show_toast(ok ? "已保存镜像前缀" : err.c_str(), ok ? 0 : 1);
            }
        },
g_ext.callback_token());
    static const char* kSignSkipOpts[2] = {"自动重签安装", "仅导出未签名 APK"};
    services_->settings_mod_register_toggle(
        kModId, "android_skip_sign", "updater", "Android 重打包模式",
        "自动重签后直接呼起安装，或仅导出 16KB 对齐未签名 APK 供外部工具签名。",
        kSignSkipOpts, 2, android_skip_sign_ ? 1 : 0, nullptr,
        [](int32_t opt, void* ud) {
            auto self = g_ext.acquire_callback(ud);
            if (!self) return;
            std::lock_guard lock(self->mutex_);
            self->android_skip_sign_ = (opt != 0);
            self->save_persisted_config();
        },
g_ext.callback_token());
    static const char* kIosHandoffs[5] = {"share", "sidestore", "altstore", "trollstore", "export_only"};
    int32_t def_ho = 0;
    for (int32_t i = 0; i < 5; ++i) {
        if (ios_handoff_ == kIosHandoffs[i]) { def_ho = i; break; }
    }
    services_->settings_mod_register_toggle(
        kModId, "ios_handoff", "updater", "iOS 安装移交方式",
        "iOS 本机生成未签名 IPA 后的移交方式：分享面板 / SideStore / AltStore / TrollStore / 仅导出。",
        kIosHandoffs, 5, def_ho, nullptr,
        [](int32_t opt, void* ud) {
            auto self = g_ext.acquire_callback(ud);
            if (!self || opt < 0 || opt >= 5) return;
            std::lock_guard lock(self->mutex_);
            self->ios_handoff_ = kIosHandoffs[opt];
            self->save_persisted_config();
        },
g_ext.callback_token());
}

ArkUpdaterStatus StandaloneUpdaterExtension::status_snapshot() const {
    std::lock_guard lock(mutex_);
    ArkUpdaterStatus st{};
    st.struct_size = sizeof(st);
    st.progress_percent = progress_percent_;
    st.current_version_code = current_version_code_;
    st.available_version_code = has_candidate_ ? candidate_.version_code : 0u;
    st.update_available = (has_candidate_ && candidate_.version_code > current_version_code_) ? 1u : 0u;
    st.busy = busy_ ? 1u : 0u;
    st.requires_native_repack = (has_candidate_ && candidate_.requires_native_repack) ? 1u : 0u;
    st.safe_mode = safe_mode_ ? 1u : 0u;
    copy_cstr(st.state, sizeof(st.state), state_);
    copy_cstr(st.platform, sizeof(st.platform), host_info_.platform[0] ? host_info_.platform : "host");
    copy_cstr(st.current_version, sizeof(st.current_version), current_version_);
    copy_cstr(st.available_version, sizeof(st.available_version), has_candidate_ ? candidate_.version : "");
    copy_cstr(st.manifest_url, sizeof(st.manifest_url), manifest_url_);
    copy_cstr(st.mirror_url, sizeof(st.mirror_url), mirror_url_);
    copy_cstr(st.ios_handoff, sizeof(st.ios_handoff), ios_handoff_);
    copy_cstr(st.last_message, sizeof(st.last_message), last_message_);
    copy_cstr(st.last_output_path, sizeof(st.last_output_path), last_output_path_);
    return st;
}

bool StandaloneUpdaterExtension::configure(std::string_view manifest_url,
                                           std::string_view pubkey_hex,
                                           std::string_view mirror_url,
                                           std::string_view ios_handoff,
                                           std::string* out_err) {
    const std::string mu = trim_ws(manifest_url);
    const std::string pk = trim_ws(pubkey_hex);
    const std::string mir = trim_ws(mirror_url);
    const std::string ho = trim_ws(ios_handoff);

    if (!is_allowed_http_url(mu)) {
        if (out_err) *out_err = "manifest_url must use https:// (or loopback http://127.0.0.1)";
        return false;
    }
    if (!is_allowed_http_url(mir)) {
        if (out_err) *out_err = "mirror_url must use https:// (or loopback http://127.0.0.1)";
        return false;
    }
    if (net_ && net_->is_official_url) {
        if ((!mu.empty() && net_->is_official_url(mu.c_str())) ||
            (!mir.empty() && net_->is_official_url(mir.c_str()))) {
            if (out_err) *out_err = "Update URLs must not target official *.lowiro.com hosts";
            return false;
        }
    }
    if (!pk.empty() && !is_hex_of_len(pk, 64u)) {
        if (out_err) *out_err = "public_key_hex must be a 64-character hex Ed25519 public key";
        return false;
    }
    if (!ho.empty() && ho != "share" && ho != "sidestore" && ho != "altstore" &&
        ho != "trollstore" && ho != "export_only") {
        if (out_err) *out_err = "ios_handoff must be share|sidestore|altstore|trollstore|export_only";
        return false;
    }

    std::lock_guard lock(mutex_);
    manifest_url_ = mu;
    if (!pk.empty()) public_key_hex_ = pk;
    mirror_url_ = mir;
    if (!ho.empty()) ios_handoff_ = ho;
    save_persisted_config();
    return true;
}

bool StandaloneUpdaterExtension::configure_android_signing(std::string_view keystore_path,
                                                           std::string_view alias,
                                                           std::string_view password,
                                                           bool skip_sign,
                                                           std::string* out_err) {
    std::lock_guard lock(mutex_);
    if (!keystore_path.empty()) {
        std::error_code ec;
        if (!fs::is_regular_file(fs::path(keystore_path), ec) || ec) {
            if (out_err) *out_err = "Android keystore file not found";
            return false;
        }
    }
    android_keystore_path_ = std::string(keystore_path);
    if (!alias.empty()) android_keystore_alias_ = std::string(alias);
    if (!password.empty()) android_keystore_pass_ = std::string(password);
    android_skip_sign_ = skip_sign;
    save_persisted_config();
    return true;
}

std::string StandaloneUpdaterExtension::resolve_download_url_locked(const std::string& raw_url) const {
    if (mirror_url_.empty() || raw_url.empty()) return raw_url;
    std::string prefix = mirror_url_;
    if (prefix.back() != '/') prefix.push_back('/');
    if (raw_url.starts_with("https://") || raw_url.starts_with("http://")) {
        return prefix + raw_url;
    }
    return prefix + raw_url;
}

bool StandaloneUpdaterExtension::artifact_matches_host(const ReleaseArtifact& a) const noexcept {
    const std::string_view host_plat = host_info_.platform[0] ? std::string_view(host_info_.platform) : std::string_view("host");
    const std::string_view host_arch = host_info_.arch[0] ? std::string_view(host_info_.arch) : std::string_view("x64");
    const bool plat_ok = (a.platform.empty() || a.platform == "any" || a.platform == host_plat);
    const bool arch_ok = (a.arch.empty() || a.arch == "any" || a.arch == host_arch);
    return plat_ok && arch_ok;
}

bool StandaloneUpdaterExtension::parse_and_stage_manifest_locked(std::string_view raw_json,
                                                                 std::string_view sig_hex,
                                                                 std::string* out_err) {
    if (public_key_hex_.size() != 64u) {
        if (out_err) *out_err = "Trusted publisher Ed25519 public_key_hex is not configured";
        return false;
    }
    const std::string clean_sig = trim_ws(sig_hex);
    if (!is_hex_of_len(clean_sig, 128u)) {
        if (out_err) *out_err = "Invalid Ed25519 signature format (expected 128-hex)";
        return false;
    }
    if (!platform_ || !ARK_API_HAS_FIELD(platform_, ArkPlatformBridgeAPI, ed25519_verify_hex)) {
        if (out_err) *out_err = "PlatformBridge Ed25519 verifier unavailable";
        return false;
    }

    std::string signed_msg;
    signed_msg.reserve(kManifestSigDomain.size() + raw_json.size());
    signed_msg.append(kManifestSigDomain);
    signed_msg.append(raw_json);
    if (!platform_->ed25519_verify_hex(clean_sig.c_str(), signed_msg.data(), signed_msg.size(),
                                       public_key_hex_.c_str())) {
        if (out_err) *out_err = "Manifest Ed25519 signature verification FAILED (fail-closed rejected)";
        return false;
    }

    MiniJson root;
    if (!MiniJsonParser(raw_json).parse(root) || root.type != MiniJson::Type::Obj) {
        if (out_err) *out_err = "Malformed release-manifest.json";
        return false;
    }

    VerifiedReleaseManifest parsed{};
    parsed.schema = static_cast<uint32_t>(root.find("manifest_schema") ? root.find("manifest_schema")->as_u64(0) : 0);
    if (parsed.schema != 1u) {
        if (out_err) *out_err = "Unsupported manifest_schema (expected 1)";
        return false;
    }
    parsed.channel = root.find("channel") ? root.find("channel")->as_str("stable") : "stable";
    parsed.version = root.find("version") ? root.find("version")->as_str() : "";
    parsed.version_code = static_cast<uint32_t>(root.find("version_code") ? root.find("version_code")->as_u64(0) : 0);
    if (parsed.version.empty() || parsed.version_code == 0u) {
        if (out_err) *out_err = "Release manifest missing version or version_code";
        return false;
    }
    parsed.requires_static_bridge_version =
        static_cast<uint32_t>(root.find("requires_static_bridge_version")
                                  ? root.find("requires_static_bridge_version")->as_u64(0)
                                  : 0);
    parsed.notes = root.find("notes") ? root.find("notes")->as_str() : "";

    const MiniJson* arts = root.find("artifacts");
    if (!arts || arts->type != MiniJson::Type::Arr) {
        if (out_err) *out_err = "Release manifest missing artifacts array";
        return false;
    }
    for (const auto& item : arts->arr) {
        if (item.type != MiniJson::Type::Obj) continue;
        ReleaseArtifact a{};
        a.id = item.find("id") ? item.find("id")->as_str() : "";
        a.platform = item.find("platform") ? item.find("platform")->as_str("any") : "any";
        a.arch = item.find("arch") ? item.find("arch")->as_str("any") : "any";
        a.layer = item.find("layer") ? item.find("layer")->as_str() : "";
        a.target_path = item.find("target_path") ? item.find("target_path")->as_str() : "";
        a.url = item.find("url") ? item.find("url")->as_str() : "";
        a.sha256 = item.find("sha256") ? item.find("sha256")->as_str() : "";
        a.size = item.find("size") ? item.find("size")->as_u64(0) : 0;
        a.align = static_cast<uint32_t>(item.find("align") ? item.find("align")->as_u64(0) : 0);
        if (a.id.empty() || a.url.empty() || !is_hex_of_len(a.sha256, 64u)) {
            if (out_err) *out_err = "Invalid artifact entry in manifest: " + a.id;
            return false;
        }
        if (!is_allowed_http_url(a.url) || (net_ && net_->is_official_url && net_->is_official_url(a.url.c_str()))) {
            if (out_err) *out_err = "Blocked artifact URL in manifest: " + a.id;
            return false;
        }
        if (!artifact_matches_host(a)) continue;
        if (a.size > kMaxArtifactDownloadBytes) {
            if (out_err) *out_err = "Artifact exceeds the download size limit: " + a.id;
            return false;
        }
        if (a.layer == "native_apk" || a.layer == "native_ipa") {
            if (a.target_path.empty() || a.target_path.find("..") != std::string::npos) {
                if (out_err) *out_err = "Invalid native artifact target_path: " + a.id;
                return false;
            }
            parsed.requires_native_repack = true;
        }
        parsed.matching_artifacts.push_back(std::move(a));
    }

    candidate_ = std::move(parsed);
    has_candidate_ = true;
    state_ = (candidate_.version_code > current_version_code_) ? "update_available" : "up_to_date";
    progress_percent_ = 100;
    last_message_ = (candidate_.version_code > current_version_code_)
                        ? ("Verified release " + candidate_.version + " (" +
                           std::to_string(candidate_.matching_artifacts.size()) + " artifacts)")
                        : ("Already up to date (" + current_version_ + ")");
    return true;
}

bool StandaloneUpdaterExtension::verify_manifest_blob(std::string_view manifest_json,
                                                      std::string_view sig_hex,
                                                      std::string* out_err) {
    std::lock_guard lock(mutex_);
    if (busy_) {
        if (out_err) *out_err = "Updater is busy";
        return false;
    }
    return parse_and_stage_manifest_locked(manifest_json, sig_hex, out_err);
}

bool StandaloneUpdaterExtension::check_for_updates(std::string* out_err) {
    std::lock_guard lock(mutex_);
    if (busy_) {
        if (out_err) *out_err = "Update operation already in progress";
        return false;
    }
    if (!net_ || !net_->request) {
        if (out_err) *out_err = "NetService unavailable";
        return false;
    }
    if (manifest_url_.empty() || public_key_hex_.size() != 64u) {
        if (out_err) *out_err = "Configure manifest_url and 64-hex Ed25519 public_key_hex first";
        return false;
    }
    const std::string url = resolve_download_url_locked(manifest_url_);
    ArkNetRequestSpec spec{};
    spec.url = url.c_str();
    spec.method = "GET";
    spec.follow_redirects = 1;
    spec.max_redirects = 4;
    spec.total_timeout_ms = 20000;
    spec.max_body_bytes = 2u * 1024u * 1024u;
    char err_buf[256]{};
    const uint64_t req = net_->request(
        kModId, &spec,
        [](const ArkNetResponseView* resp, void* ud) {
            if (auto self = g_ext.acquire_callback(ud); self && resp) {
                self->handle_manifest_fetched(*resp);
            }
        },
        nullptr, g_ext.callback_token(), err_buf, sizeof(err_buf));
    if (req == 0) {
        if (out_err) *out_err = err_buf[0] ? err_buf : "Failed submitting manifest request";
        return false;
    }
    busy_ = true;
    active_net_req_ = req;
    state_ = "checking";
    progress_percent_ = 10;
    last_message_ = "Fetching release manifest...";
    return true;
}

void StandaloneUpdaterExtension::handle_manifest_fetched(const ArkNetResponseView& resp) {
    std::lock_guard lock(mutex_);
    if (resp.request_id != active_net_req_) return;
    active_net_req_ = 0;
    if ((resp.error && resp.error[0]) || resp.status < 200 || resp.status >= 300 || !resp.body || resp.body_len == 0) {
        busy_ = false;
        state_ = "error";
        last_message_ = "Failed fetching manifest: HTTP " + std::to_string(resp.status) + " " +
                        (resp.error ? std::string(resp.error) : "");
        return;
    }
    pending_manifest_raw_.assign(resp.body, resp.body_len);
    const std::string sig_url = resolve_download_url_locked(manifest_url_ + ".sig");
    ArkNetRequestSpec spec{};
    spec.url = sig_url.c_str();
    spec.method = "GET";
    spec.follow_redirects = 1;
    spec.max_redirects = 4;
    spec.total_timeout_ms = 20000;
    spec.max_body_bytes = 4096;
    char err_buf[256]{};
    const uint64_t req = net_->request(
        kModId, &spec,
        [](const ArkNetResponseView* r, void* ud) {
            if (auto self = g_ext.acquire_callback(ud); self && r) {
                self->handle_signature_fetched(*r);
            }
        },
        nullptr, g_ext.callback_token(), err_buf, sizeof(err_buf));
    if (req == 0) {
        busy_ = false;
        state_ = "error";
        last_message_ = err_buf[0] ? err_buf : "Failed requesting manifest signature";
        return;
    }
    active_net_req_ = req;
    progress_percent_ = 50;
    last_message_ = "Fetching Ed25519 signature...";
}

void StandaloneUpdaterExtension::handle_signature_fetched(const ArkNetResponseView& resp) {
    std::lock_guard lock(mutex_);
    if (resp.request_id != active_net_req_) return;
    active_net_req_ = 0;
    busy_ = false;
    if ((resp.error && resp.error[0]) || resp.status < 200 || resp.status >= 300 || !resp.body) {
        state_ = "error";
        last_message_ = "Failed fetching manifest .sig: HTTP " + std::to_string(resp.status);
        pending_manifest_raw_.clear();
        return;
    }
    std::string err;
    const bool ok = parse_and_stage_manifest_locked(
        pending_manifest_raw_, std::string_view(resp.body, resp.body_len), &err);
    pending_manifest_raw_.clear();
    if (!ok) {
        state_ = "error";
        last_message_ = err;
    }
}

bool StandaloneUpdaterExtension::apply_update(bool allow_downgrade, std::string* out_err) {
    std::lock_guard lock(mutex_);
    if (busy_) {
        if (out_err) *out_err = "Update already in progress";
        return false;
    }
    if (!has_candidate_) {
        if (out_err) *out_err = "No verified release manifest loaded; run check first";
        return false;
    }
    if (!allow_downgrade && candidate_.version_code < current_version_code_) {
        if (out_err) *out_err = "Anti-downgrade guard blocked older version_code";
        return false;
    }
    if (candidate_.matching_artifacts.empty()) {
        if (out_err) *out_err = "No matching artifacts for this platform/arch in manifest";
        return false;
    }
    const bool has_hotfix = std::any_of(candidate_.matching_artifacts.begin(), candidate_.matching_artifacts.end(),
                                       [](const ReleaseArtifact& art) { return is_hotfix_layer(art.layer); });
    if (has_hotfix && (!services_ || !services_->storage_set_string ||
                       candidate_.version_code <= std::max(current_version_code_, installed_hotfix_code_) ||
                       candidate_.channel.empty() || candidate_.channel.find_first_of("\r\n") != std::string::npos ||
                       candidate_.version.find_first_of("\r\n") != std::string::npos ||
                       candidate_.channel.size() + candidate_.version.size() > 480 ||
                       (!installed_hotfix_channel_.empty() && candidate_.channel != installed_hotfix_channel_))) {
        if (out_err) *out_err = "Hotfix requires a newer version in the installed release channel and persistent storage";
        return false;
    }
    if (candidate_.requires_native_repack &&
        std::string_view(host_info_.platform) == "ios" &&
        candidate_.requires_static_bridge_version > 0 &&
        host_info_.has_static_bridge == 0) {
        if (out_err) *out_err = "Target iOS release requires AOT Static Bridge; re-patch base IPA with ark_patcher.py";
        return false;
    }
    if (!net_ || !net_->request) {
        if (out_err) *out_err = "NetService unavailable";
        return false;
    }

    busy_ = true;
    allow_downgrade_active_ = allow_downgrade;
    download_cursor_ = 0;
    state_ = "downloading";
    progress_percent_ = 5;
    last_message_ = "Downloading verified update artifacts...";
    start_next_artifact_download_locked();
    return true;
}

void StandaloneUpdaterExtension::start_next_artifact_download_locked() {
    if (download_cursor_ >= candidate_.matching_artifacts.size()) {
        execute_staged_updates_locked();
        return;
    }
    auto& art = candidate_.matching_artifacts[download_cursor_];
    auto filename = artifact_filename(art.id);
    if (is_hotfix_layer(art.layer)) filename += ".amod";
    const fs::path dst = data_dir_ / "staging" / filename;
    art.staged_file = dst.string();

    const std::string url = resolve_download_url_locked(art.url);
    ArkNetRequestSpec spec{};
    spec.url = url.c_str();
    spec.method = "GET";
    spec.follow_redirects = 1;
    spec.max_redirects = 4;
    spec.total_timeout_ms = 180000;
    // Older hosts otherwise apply their in-memory default to disk downloads.
    spec.max_body_bytes = art.size == 0 ? kMaxArtifactDownloadBytes : static_cast<uint32_t>(art.size);
    spec.download_path = art.staged_file.c_str();
    spec.expected_sha256 = art.sha256.c_str();

    char err_buf[256]{};
    const uint64_t req = net_->request(
        kModId, &spec,
        [](const ArkNetResponseView* resp, void* ud) {
            if (auto self = g_ext.acquire_callback(ud); self && resp) {
                self->handle_artifact_downloaded(*resp);
            }
        },
        nullptr, g_ext.callback_token(), err_buf, sizeof(err_buf));
    if (req == 0) {
        busy_ = false;
        state_ = "error";
        last_message_ = "Download failed to start for " + art.id + ": " + err_buf;
        return;
    }
    active_net_req_ = req;
    const size_t total = std::max<size_t>(1u, candidate_.matching_artifacts.size());
    progress_percent_ = static_cast<uint32_t>(5u + (download_cursor_ * 55u) / total);
    last_message_ = "Downloading " + art.id + " (" + std::to_string(download_cursor_ + 1) +
                    "/" + std::to_string(total) + ")";
}

void StandaloneUpdaterExtension::handle_artifact_downloaded(const ArkNetResponseView& resp) {
    std::lock_guard lock(mutex_);
    if (resp.request_id != active_net_req_) return;
    active_net_req_ = 0;
    if ((resp.error && resp.error[0]) || resp.status < 200 || resp.status >= 300) {
        busy_ = false;
        state_ = "error";
        last_message_ = "Artifact download failed: HTTP " + std::to_string(resp.status) + " " +
                        (resp.error ? std::string(resp.error) : "");
        return;
    }
    auto& art = candidate_.matching_artifacts[download_cursor_];
    if (platform_ && platform_->sha256_file) {
        char got_hex[65]{};
        char err_buf[128]{};
        if (!platform_->sha256_file(art.staged_file.c_str(), got_hex, err_buf, sizeof(err_buf)) ||
            std::string_view(got_hex) != art.sha256) {
            std::error_code ec;
            fs::remove(art.staged_file, ec);
            busy_ = false;
            state_ = "error";
            last_message_ = "SHA-256 verification mismatch for " + art.id;
            return;
        }
    }
    ++download_cursor_;
    start_next_artifact_download_locked();
}

void StandaloneUpdaterExtension::execute_staged_updates_locked() {
    std::vector<ReleaseArtifact> native_items;
    uint32_t l1_applied = 0;
    bool need_reload = false;

    for (const auto& art : candidate_.matching_artifacts) {
        if (art.layer == "profile_amod") {
            if (!services_ || !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, manager_install_profile_package)) {
                busy_ = false;
                state_ = "error";
                last_message_ = "Profile installer service unavailable";
                return;
            }
            char err_buf[256]{};
            if (!services_->manager_install_profile_package(art.staged_file.c_str(), err_buf, sizeof(err_buf))) {
                busy_ = false;
                state_ = "error";
                last_message_ = "Failed installing profile " + art.id + ": " + err_buf;
                return;
            }
            ++l1_applied;
        } else if (art.layer == "mod_amod") {
            if (!services_ || !ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, manager_import_mod_archive)) {
                busy_ = false;
                state_ = "error";
                last_message_ = "Mod archive installer service unavailable";
                return;
            }
            uint32_t imported = 0;
            char err_buf[256]{};
            if (!services_->manager_import_mod_archive(art.staged_file.c_str(), art.id.c_str(),
                                                       &imported, err_buf, sizeof(err_buf))) {
                busy_ = false;
                state_ = "error";
                last_message_ = "Failed importing mod " + art.id + ": " + err_buf;
                return;
            }
            ++l1_applied;
            need_reload = true;
        } else if (art.layer == "native_apk" || art.layer == "native_ipa") {
            native_items.push_back(art);
        }
    }

    if (l1_applied > 0) {
        installed_hotfix_channel_ = candidate_.channel;
        installed_hotfix_code_ = candidate_.version_code;
        const std::string record = std::to_string(installed_hotfix_code_) + "\n" +
                                   installed_hotfix_channel_ + "\n" + candidate_.version;
        if (!services_->storage_set_string(kStorageBucket, "installed_hotfix", record.c_str())) {
            busy_ = false;
            state_ = "error";
            last_message_ = "Applied hotfix packages but could not persist release version";
            return;
        }
    }
    if (need_reload && services_ && ARK_API_HAS_FIELD(services_, ArkRuntimeServicesAPI, manager_reload_all)) {
        (void)services_->manager_reload_all();
    }

    if (native_items.empty()) {
        current_version_ = candidate_.version;
        current_version_code_ = candidate_.version_code;
        busy_ = false;
        state_ = "completed";
        progress_percent_ = 100;
        last_message_ = "Applied " + std::to_string(l1_applied) + " hot-update package(s) (no repack needed)";
        return;
    }

    trigger_native_repack_locked(native_items);
}

void StandaloneUpdaterExtension::trigger_native_repack_locked(const std::vector<ReleaseArtifact>& native_items) {
    if (!platform_ || !ARK_API_HAS_FIELD(platform_, ArkPlatformBridgeAPI, repackage_and_install_update)) {
        busy_ = false;
        state_ = "error";
        last_message_ = "On-device repackager bridge unavailable";
        return;
    }

    const bool is_ios = (native_items[0].layer == "native_ipa");
    const std::string ext_suffix = is_ios ? ".ipa" : ".apk";
    const fs::path out_pkg = data_dir_ / "exports" / ("ArkModLoader-" + sanitize_filename(candidate_.version) + ext_suffix);

    std::ostringstream js;
    js << "{\"mode\":\"" << (is_ios ? "ios_ipa" : "android_apk") << "\""
       << ",\"output_path\":\"" << json_escape(out_pkg.string()) << "\"";
    if (host_info_.source_path[0]) {
        js << ",\"source_path\":\"" << json_escape(host_info_.source_path) << "\"";
    }
    if (is_ios) {
        js << ",\"handoff\":\"" << json_escape(ios_handoff_) << "\""
           << ",\"restore_original_bundle_id\":true";
    } else {
        js << ",\"install\":" << (android_skip_sign_ ? "false" : "true")
           << ",\"skip_sign\":" << (android_skip_sign_ ? "true" : "false")
           << ",\"verify_cert_match\":true";
        if (!android_keystore_path_.empty()) {
            js << ",\"keystore_path\":\"" << json_escape(android_keystore_path_) << "\""
               << ",\"keystore_alias\":\"" << json_escape(android_keystore_alias_) << "\""
               << ",\"keystore_pass\":\"" << json_escape(android_keystore_pass_) << "\"";
        }
    }
    js << ",\"replacements\":[";
    for (size_t i = 0; i < native_items.size(); ++i) {
        if (i > 0) js << ',';
        const auto& a = native_items[i];
        const uint32_t align = a.align > 0 ? a.align : (a.target_path.ends_with(".so") ? 16384u : 4u);
        js << "{\"arc_path\":\"" << json_escape(a.target_path) << "\""
           << ",\"src_path\":\"" << json_escape(a.staged_file) << "\""
           << ",\"align\":" << align << "}";
    }
    js << "]}";

    state_ = "repackaging";
    progress_percent_ = 65;
    last_message_ = is_ios ? "Repackaging unsigned iOS IPA..." : "Repackaging & signing Android APK...";

    const std::string spec_str = js.str();
    const uint64_t req_id = platform_->repackage_and_install_update(
        kModId, spec_str.c_str(),
        [](uint64_t /*id*/, uint32_t pct, const char* stage, void* ud) {
            auto self = g_ext.acquire_callback(ud);
            if (!self) return;
            std::lock_guard lk(self->mutex_);
            self->progress_percent_ = 60u + (std::min<uint32_t>(pct, 100u) * 40u) / 100u;
            if (stage && stage[0]) self->last_message_ = stage;
        },
        [](uint64_t /*id*/, int32_t ok, const char* out_path, const char* msg, void* ud) {
            auto self = g_ext.acquire_callback(ud);
            if (!self) return;
            std::lock_guard lk(self->mutex_);
            self->busy_ = false;
            self->last_output_path_ = out_path ? out_path : "";
            self->last_message_ = msg ? msg : (ok ? "Update ready" : "Repackage failed");
            self->state_ = ok ? "completed" : "error";
            if (ok) self->progress_percent_ = 100;
        },
g_ext.callback_token());

    if (req_id == 0) {
        busy_ = false;
        state_ = "error";
        last_message_ = "Failed launching repackage job";
    }
}

uint32_t StandaloneUpdaterExtension::cleanup_temp_packages() {
    std::lock_guard lock(mutex_);
    if (busy_) return 0u;
    std::error_code ec;
    uint32_t removed = 0;
    for (const char* sub : {"staging", "exports"}) {
        const fs::path dir = data_dir_ / sub;
        if (!fs::is_directory(dir, ec)) continue;
        for (const auto& e : fs::directory_iterator(dir, ec)) {
            if (ec) break;
            if (e.is_regular_file(ec)) {
                fs::remove(e.path(), ec);
                if (!ec) ++removed;
            }
        }
    }
    return removed;
}

} // namespace ark_updater_ext

#if defined(_WIN32)
#define ARK_EXT_EXPORT extern "C" __declspec(dllexport)
#else
#define ARK_EXT_EXPORT extern "C" __attribute__((visibility("default")))
#endif

ARK_EXT_EXPORT uint32_t ark_mod_min_api_version(void) {
    return ARK_API_VERSION_PACKED;
}

ARK_EXT_EXPORT bool ark_mod_init(const ArkModContext* ctx, const ArkHostAPI* host, const ArkModMetadata** out_meta) {
    if (ark_updater_ext::g_owned_extension) return false;
    static const ArkModMetadata kMeta{
        "ark.updater",
        "Ark Community Self-Updater",
        "1.0.0",
        ARK_CAP_PLATFORM_UI | ARK_CAP_NET_ROUTE | ARK_CAP_FILE_IMPORT,
        -90,
    };
    auto extension = std::make_unique<ark_updater_ext::StandaloneUpdaterExtension>();
    if (!extension->initialize(ctx, host)) return false;
    ark_updater_ext::g_owned_extension = std::move(extension);
    if (out_meta) *out_meta = &kMeta;
    return true;
}

ARK_EXT_EXPORT void ark_mod_shutdown(void) {
    ark_updater_ext::g_ext.close_and_wait();
    ark_updater_ext::g_owned_extension.reset();
}
