/**
 * Standalone First-Party ArcCreate Scenecontrol & .arcpkg Extension (`ark.scenecontrol`).
 *
 * Architectural invariant:
 *  - Compiles strictly against public `sdk/c_api/` + `sdk/cpp/` headers and intra-extension
 *    C++20 modules ONLY.
 *  - ZERO link dependencies against `ark_fabric`, `ark_loader`, `ark_kernel`, `ark_runtime`,
 *    or any of the 28 kernel service modules.
 *  - Exports `("ark", "scenecontrol")` (`ArkScenecontrolAPI` v1.0) onto ModBus as the
 *    independent C-ABI entry point for `.arcpkg` import, ArcCreate AFF lowering, `.sc.json`
 *    loading, and load-time sandboxed Lua compilation; registers `ark.scenecontrol.*` in Lua.
 */

#include "scenecontrol_engine.hpp"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <utility>

namespace ark_scenecontrol_ext {
namespace {

namespace fs = std::filesystem;

constexpr ArkModMetadata kMetadata{
    "ark.scenecontrol",
    "Ark ArcCreate Scenecontrol & Package Extension",
    "1.0.0",
    ARK_CAP_FILE_IMPORT | ARK_CAP_CUSTOM_CHART | ARK_CAP_HUD_OVERLAY,
    0,
};

ark::sdk::ExtensionCallGate<StandaloneScenecontrolExtension> g_ext;
std::unique_ptr<StandaloneScenecontrolExtension> g_owned_ext;

void copy_cstr(char* dst, size_t cap, std::string_view src) noexcept {
    if (!dst || cap == 0u) return;
    const size_t n = std::min(src.size(), cap - 1u);
    if (n > 0u) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

fs::path path_from_utf8(std::string_view u8) {
    return fs::path(std::u8string_view(reinterpret_cast<const char8_t*>(u8.data()), u8.size()));
}

bool capi_is_ready() {
    auto s = g_ext.acquire();
    return static_cast<bool>(s);
}

bool capi_get_status(ArkScenecontrolStatus* out_status) {
    auto s = g_ext.acquire();
    if (!s || !out_status) return false;
    *out_status = s->status_snapshot();
    return true;
}

bool capi_is_arcpkg_file(const char* archive_path) {
    auto s = g_ext.acquire();
    if (!s || !archive_path) return false;
    return s->is_arcpkg_file(archive_path);
}

bool capi_import_arcpkg(const char* archive_path, const char* output_root,
                        ArkArcpkgImportSummary* out_summary, char* out_err, size_t out_err_cap) {
    auto s = g_ext.acquire();
    if (!s || !archive_path || !output_root) {
        copy_cstr(out_err, out_err_cap, "Scenecontrol extension unavailable or invalid arguments");
        return false;
    }
    std::string err;
    const bool ok = s->import_arcpkg(archive_path, output_root, out_summary, &err);
    if (!ok) copy_cstr(out_err, out_err_cap, err);
    return ok;
}

bool capi_lower_arccreate_aff(const char* aff_text, size_t aff_len, const char* song_dir,
                              char* out_native_aff, size_t out_cap, size_t* out_len,
                              char* out_err, size_t out_err_cap) {
    auto s = g_ext.acquire();
    if (!s || (!aff_text && aff_len > 0)) {
        copy_cstr(out_err, out_err_cap, "Scenecontrol extension unavailable or invalid AFF input");
        return false;
    }
    std::string lowered;
    std::string err;
    const std::string_view input(aff_text ? aff_text : "", aff_len);
    const std::string_view dir(song_dir ? song_dir : "");
    if (!s->lower_arccreate_aff(input, dir, &lowered, &err)) {
        copy_cstr(out_err, out_err_cap, err);
        return false;
    }
    if (out_len) *out_len = lowered.size();
    if (out_native_aff && out_cap > 0u) {
        if (lowered.size() + 1u > out_cap) {
            copy_cstr(out_err, out_err_cap, "Output buffer too small for lowered AFF");
            return false;
        }
        copy_cstr(out_native_aff, out_cap, lowered);
    }
    return true;
}

bool capi_load_sc_json(const char* source_id, const char* json_utf8, size_t json_len,
                       uint32_t available_context, char* out_err, size_t out_err_cap) {
    auto s = g_ext.acquire();
    if (!s || !json_utf8) {
        copy_cstr(out_err, out_err_cap, "Scenecontrol extension unavailable or null JSON");
        return false;
    }
    std::string err;
    const bool ok = s->load_sc_json(source_id ? source_id : "",
                                    std::string_view(json_utf8, json_len),
                                    available_context, &err);
    if (!ok) copy_cstr(out_err, out_err_cap, err);
    return ok;
}

bool capi_compile_lua_dir(const char* source_id, const char* scenecontrol_dir, const char* chart_stem,
                          const char* aff_text, size_t aff_len, uint32_t available_context,
                          bool export_sc_json, char* out_json, size_t out_json_cap, size_t* out_json_len,
                          char* out_err, size_t out_err_cap) {
    auto s = g_ext.acquire();
    if (!s || !scenecontrol_dir) {
        copy_cstr(out_err, out_err_cap, "Scenecontrol extension unavailable or null directory");
        return false;
    }
    std::string json_buf;
    std::string err;
    const bool ok = s->compile_lua_dir(
        source_id ? source_id : "",
        scenecontrol_dir,
        chart_stem ? chart_stem : "",
        std::string_view(aff_text ? aff_text : "", aff_len),
        available_context,
        export_sc_json,
        export_sc_json ? &json_buf : nullptr,
        &err);
    if (!ok) {
        copy_cstr(out_err, out_err_cap, err);
        return false;
    }
    if (export_sc_json) {
        if (out_json_len) *out_json_len = json_buf.size();
        if (out_json && out_json_cap > 0u) {
            if (json_buf.size() + 1u > out_json_cap) {
                copy_cstr(out_err, out_err_cap, "Output buffer too small for exported .sc.json");
                return false;
            }
            copy_cstr(out_json, out_json_cap, json_buf);
        }
    }
    return true;
}

bool capi_sample_active(double timing_ms, double score, double combo,
                        double bpm, bool is_mirror_on) {
    auto s = g_ext.acquire();
    return s && s->sample_active(timing_ms, score, combo, bpm, is_mirror_on);
}

void capi_reset_active(bool reset_random) {
    if (auto s = g_ext.acquire()) s->reset_active(reset_random);
}

void capi_clear_active() {
    if (auto s = g_ext.acquire()) s->clear_active();
}

void capi_unregister_mod(const char* mod_id) {
    if (auto s = g_ext.acquire(); s && mod_id) s->unregister_mod(mod_id);
}

const ArkScenecontrolAPI kScenecontrolApiTable{
    ARK_SCENECONTROL_API_VERSION,
    static_cast<uint32_t>(sizeof(ArkScenecontrolAPI)),
    &capi_is_ready,
    &capi_get_status,
    &capi_is_arcpkg_file,
    &capi_import_arcpkg,
    &capi_lower_arccreate_aff,
    &capi_load_sc_json,
    &capi_compile_lua_dir,
    &capi_sample_active,
    &capi_reset_active,
    &capi_clear_active,
    &capi_unregister_mod,
};

} // namespace

ark::sdk::ExtensionCallGate<StandaloneScenecontrolExtension>::Lease active_extension() noexcept {
    return g_ext.acquire();
}

StandaloneScenecontrolExtension::~StandaloneScenecontrolExtension() {
    shutdown();
}

bool StandaloneScenecontrolExtension::init(const ArkModContext* ctx, const ArkHostAPI* host) {
    if (!sdk_.bind(ctx, host)) return false;

    const std::string_view dir = sdk_.data_dir();
    if (!dir.empty()) {
        std::error_code ec;
        const fs::path cdir = path_from_utf8(dir) / "sc_cache";
        fs::create_directories(cdir, ec);
        cache_dir_ = std::string(dir) + "/sc_cache";
    }

    platform_ = sdk_.platform();
    if (!platform_) {
        platform_ = sdk_.import_api<ArkPlatformBridgeAPI>(
            ARK_PLATFORM_BRIDGE_API_MOD_ID, ARK_PLATFORM_BRIDGE_API_NAME, 0x00010000u);
    }

    auto sub_exit = sdk_.on_binary_event(
        ARK_GAMEPLAY_TOPIC_EXIT,
        [](const ArkModBinaryEvent* ev, void* ud) {
            if (ark::sdk::decode_binary_event<ArkGameplayExitEvent, ARK_GAMEPLAY_TAG_EXIT>(ev)) {
                if (auto self = g_ext.acquire_callback(ud)) self->clear_active();
            }
        },
        g_ext.callback_token());
    if (sub_exit) subs_.add(std::move(sub_exit));

    auto sub_unload = sdk_.on_binary_event(
        ARK_EVENT_TOPIC_MOD_UNLOADED,
        [](const ArkModBinaryEvent* ev, void* ud) {
            if (const auto* p = ark::sdk::decode_binary_event<ArkModUnloadedEvent, ARK_EVENT_TAG_MOD_UNLOADED>(ev)) {
                if (auto self = g_ext.acquire_callback(ud)) self->unregister_mod(p->mod_id);
            }
        },
        g_ext.callback_token());
    if (sub_unload) subs_.add(std::move(sub_unload));

    api_export_ = sdk_.export_api(ARK_SCENECONTROL_API_NAME,
                                  ARK_SCENECONTROL_API_VERSION,
                                  &kScenecontrolApiTable,
                                  static_cast<uint32_t>(sizeof(ArkScenecontrolAPI)));
    if (!api_export_) {
        shutdown();
        return false;
    }

    if (sdk_.lua()) {
        lua_registered_ = register_scenecontrol_lua_namespace(sdk_.ctx(), sdk_.lua());
    }

    sdk_.log(ARK_LOG_INFO, kMetadata.id,
             lua_registered_
                 ? "Standalone C-ABI scenecontrol extension initialized (ArkScenecontrolAPI + ark.scenecontrol.*)"
                 : "Standalone C-ABI scenecontrol extension initialized (ArkScenecontrolAPI only)");
    return true;
}

void StandaloneScenecontrolExtension::shutdown() {
    clear_active();
    subs_.clear();
    if (lua_registered_ && sdk_.lua()) {
        unregister_scenecontrol_lua_namespace(sdk_.ctx(), sdk_.lua());
        lua_registered_ = false;
    }
    api_export_.reset();
    platform_ = nullptr;
    sdk_.reset();
}

ArcCreateZipOps StandaloneScenecontrolExtension::make_zip_ops() const noexcept {
    ArcCreateZipOps ops;
    const ArkPlatformBridgeAPI* plat = platform_;
    ops.extract_zip_secure = [plat](const std::string& zp, const std::string& dst,
                                    uint32_t& out_files, uint64_t& out_bytes, std::string& out_err) -> bool {
        if (!plat || !ARK_API_HAS_FIELD(plat, ArkPlatformBridgeAPI, extract_zip_secure) ||
            !plat->extract_zip_secure) {
            out_err = "Host platform_bridge extract_zip_secure API unavailable";
            return false;
        }
        char err_buf[256]{};
        const bool ok = plat->extract_zip_secure(
            zp.c_str(), dst.c_str(), &out_files, &out_bytes, err_buf, sizeof(err_buf)) != 0;
        if (!ok) out_err = err_buf[0] ? std::string(err_buf) : std::string("ZIP extraction failed");
        return ok;
    };
    ops.create_zip_secure = [plat](const std::string& src_dir, const std::string& zp,
                                   uint32_t& out_files, uint64_t& out_bytes, std::string& out_err) -> bool {
        if (!plat || !ARK_API_HAS_FIELD(plat, ArkPlatformBridgeAPI, create_zip_secure) ||
            !plat->create_zip_secure) {
            out_err = "Host platform_bridge create_zip_secure API unavailable";
            return false;
        }
        char err_buf[256]{};
        const bool ok = plat->create_zip_secure(
            src_dir.c_str(), zp.c_str(), &out_files, &out_bytes, err_buf, sizeof(err_buf)) != 0;
        if (!ok) out_err = err_buf[0] ? std::string(err_buf) : std::string("ZIP creation failed");
        return ok;
    };
    return ops;
}

ArkScenecontrolStatus StandaloneScenecontrolExtension::status_snapshot() const {
    std::lock_guard lock(mutex_);
    ArkScenecontrolStatus st{};
    st.struct_size = static_cast<uint32_t>(sizeof(st));
    st.ready = 1u;
    st.has_active_graph = has_active_graph_ ? 1u : 0u;
    st.lua_compiler_available = 1u;
    if (has_active_graph_) {
        st.feature_flags = active_graph_.feature_flags();
        st.required_context = active_graph_.required_context();
        st.node_count = static_cast<uint32_t>(active_graph_.node_count());
        st.controller_count = active_caps_.total_controllers;
        st.runnable_controllers = active_caps_.runnable_controllers;
        st.degraded_controllers = active_caps_.degraded_controllers;
        copy_cstr(st.active_source_id, sizeof(st.active_source_id), active_source_id_);
    }
    return st;
}

bool StandaloneScenecontrolExtension::is_arcpkg_file(std::string_view archive_path) const {
    return ArcCreatePackageImporter::is_arcpkg(std::string(archive_path));
}

bool StandaloneScenecontrolExtension::import_arcpkg(
    std::string_view archive_path, std::string_view output_root,
    ArkArcpkgImportSummary* out_summary, std::string* out_err) const {
    const ArcCreateImportResult res = ArcCreatePackageImporter::import_package(
        std::string(archive_path), std::string(output_root), make_zip_ops());
    if (!res.ok) {
        if (out_err) *out_err = res.error;
        return false;
    }
    if (out_summary) {
        ArkArcpkgImportSummary sum{};
        sum.struct_size = static_cast<uint32_t>(sizeof(sum));
        sum.level_count = static_cast<uint32_t>(res.levels.size());
        sum.pack_count = static_cast<uint32_t>(res.packs.size());
        uint32_t total_diffs = 0;
        bool has_lua = false;
        bool has_sc = false;
        for (const auto& lvl : res.levels) {
            total_diffs += static_cast<uint32_t>(lvl.difficulties.size());
            if (lvl.has_lua_scenecontrol) has_lua = true;
            if (lvl.has_compiled_scenecontrol) has_sc = true;
        }
        sum.difficulty_count = total_diffs;
        sum.has_lua_scenecontrol = has_lua ? 1u : 0u;
        sum.has_compiled_scenecontrol = has_sc ? 1u : 0u;
        if (!res.levels.empty()) {
            copy_cstr(sum.first_song_id, sizeof(sum.first_song_id), res.levels[0].song_id);
            copy_cstr(sum.first_output_dir, sizeof(sum.first_output_dir), res.levels[0].output_dir);
        }
        *out_summary = sum;
    }
    return true;
}

std::optional<ArkArcpkgImportSummary> StandaloneScenecontrolExtension::import_arcpkg_opt(
    std::string_view archive_path, std::string_view output_root) const {
    ArkArcpkgImportSummary sum{};
    std::string err;
    if (!import_arcpkg(archive_path, output_root, &sum, &err)) return std::nullopt;
    return sum;
}

bool StandaloneScenecontrolExtension::lower_arccreate_aff(
    std::string_view aff_text, std::string_view song_dir,
    std::string* out_native_aff, std::string* out_err) const {
    AcAffParseOptions opts;
    if (!song_dir.empty()) {
        std::error_code ec;
        const fs::path base_dir = fs::weakly_canonical(path_from_utf8(song_dir), ec);
        if (!ec && fs::is_directory(base_dir, ec)) {
            opts.resolve_file = [base_dir](std::string_view rel) -> std::optional<std::string> {
                std::error_code lec;
                const fs::path target = base_dir / path_from_utf8(rel);
                if (fs::is_symlink(target, lec) || !fs::is_regular_file(target, lec)) return std::nullopt;
                const fs::path canon = fs::weakly_canonical(target, lec);
                if (lec) return std::nullopt;
                auto bit = base_dir.begin(), cit = canon.begin();
                for (; bit != base_dir.end(); ++bit, ++cit) {
                    if (cit == canon.end() || *cit != *bit) return std::nullopt;
                }
                std::ifstream ifs(canon, std::ios::binary);
                if (!ifs) return std::nullopt;
                return std::string(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
            };
        }
    }
    const AcAffCompileResult compiled = ArcCreateAffCompiler::compile(aff_text, opts);
    if (!compiled.ok) {
        if (out_err) *out_err = compiled.error;
        return false;
    }
    if (out_native_aff) *out_native_aff = compiled.native_aff;
    return true;
}

std::optional<std::string> StandaloneScenecontrolExtension::lower_arccreate_aff_opt(
    std::string_view aff_text, std::string_view song_dir) const {
    std::string lowered, err;
    if (!lower_arccreate_aff(aff_text, song_dir, &lowered, &err)) return std::nullopt;
    return lowered;
}

bool StandaloneScenecontrolExtension::load_sc_json(
    std::string_view source_id, std::string_view json_utf8,
    uint32_t available_context, std::string* out_err) {
    ark_scenecontrol::ScGraph graph;
    std::string err;
    if (!ark_scenecontrol::ScGraph::parse_sc_json(json_utf8, &graph, &err)) {
        if (out_err) *out_err = std::move(err);
        return false;
    }
    const uint32_t mask = (available_context == 0u) ? ark_scenecontrol::SC_CTX_ALL : available_context;
    const auto caps = graph.apply_available_context(mask);

    std::lock_guard lock(mutex_);
    active_graph_ = std::move(graph);
    active_caps_ = caps;
    active_source_id_ = std::string(source_id);
    has_active_graph_ = true;
    return true;
}

bool StandaloneScenecontrolExtension::load_sc_json_lua(
    std::string_view source_id, std::string_view json_utf8,
    int32_t available_context, std::string* out_err) {
    const uint32_t mask = (available_context < 0)
                              ? ark_scenecontrol::SC_CTX_ALL
                              : static_cast<uint32_t>(available_context);
    return load_sc_json(source_id, json_utf8, mask, out_err);
}

bool StandaloneScenecontrolExtension::compile_lua_dir(
    std::string_view source_id, std::string_view scenecontrol_dir,
    std::string_view chart_stem, std::string_view aff_text,
    uint32_t available_context, bool export_sc_json,
    std::string* out_json, std::string* out_err) {
    ark_scenecontrol::ScLuaCompileOptions opts;
    opts.scenecontrol_dir = std::string(scenecontrol_dir);
    opts.chart_stem = std::string(chart_stem);
    opts.export_json = export_sc_json;
    if (!cache_dir_.empty()) {
        opts.cache_dir = cache_dir_;
        opts.enable_cache = true;
    }
    if (!aff_text.empty()) {
        const auto aff_res = ArcCreateAffCompiler::compile(aff_text);
        if (aff_res.ok) {
            opts.aff_events = aff_res.scenecontrol_events;
        }
    }

    auto compiled = ark_scenecontrol::ScenecontrolLuaCompiler::compile(opts);
    if (!compiled.ok) {
        if (out_err) *out_err = std::move(compiled.error);
        return false;
    }

    const uint32_t mask = (available_context == 0u) ? ark_scenecontrol::SC_CTX_ALL : available_context;
    const auto caps = compiled.graph.apply_available_context(mask);
    if (export_sc_json && out_json) {
        *out_json = std::move(compiled.exported_json);
    }

    std::lock_guard lock(mutex_);
    active_graph_ = std::move(compiled.graph);
    active_caps_ = caps;
    active_source_id_ = std::string(source_id);
    has_active_graph_ = true;
    return true;
}

bool StandaloneScenecontrolExtension::compile_lua_dir_lua(
    std::string_view source_id, std::string_view scenecontrol_dir,
    std::string_view chart_stem, std::string_view aff_text,
    int32_t available_context, std::string* out_err) {
    const uint32_t mask = (available_context < 0)
                              ? ark_scenecontrol::SC_CTX_ALL
                              : static_cast<uint32_t>(available_context);
    return compile_lua_dir(source_id, scenecontrol_dir, chart_stem, aff_text, mask, false, nullptr, out_err);
}

bool StandaloneScenecontrolExtension::sample_active(
    double timing_ms, double score, double combo,
    double bpm, bool is_mirror_on) noexcept {
    std::lock_guard lock(mutex_);
    if (!has_active_graph_) return false;
    ark_scenecontrol::ScContext ctx{};
    ctx.timing = timing_ms;
    ctx.score = score;
    ctx.combo = combo;
    ctx.bpm = bpm;
    ctx.is_mirror_on = is_mirror_on ? 1.0 : 0.0;
    return active_graph_.sample(ctx);
}

void StandaloneScenecontrolExtension::reset_active(bool reset_random) noexcept {
    std::lock_guard lock(mutex_);
    if (!has_active_graph_) return;
    active_graph_.reset_triggers();
    if (reset_random) active_graph_.reset_random();
}

void StandaloneScenecontrolExtension::clear_active() noexcept {
    std::lock_guard lock(mutex_);
    has_active_graph_ = false;
    active_source_id_.clear();
    active_graph_ = ark_scenecontrol::ScGraph{};
    active_caps_ = ark_scenecontrol::ScCapabilityReport{};
}

void StandaloneScenecontrolExtension::unregister_mod(std::string_view mod_id) noexcept {
    std::lock_guard lock(mutex_);
    if (has_active_graph_ && !mod_id.empty() && active_source_id_ == mod_id) {
        has_active_graph_ = false;
        active_source_id_.clear();
        active_graph_ = ark_scenecontrol::ScGraph{};
        active_caps_ = ark_scenecontrol::ScCapabilityReport{};
    }
}

} // namespace ark_scenecontrol_ext

ARK_SDK_PLUGIN_EXPORT uint32_t ark_mod_min_api_version(void) {
    return ARK_API_MAKE_VERSION(2u, 0u);
}

ARK_SDK_PLUGIN_EXPORT bool ark_mod_init(const ArkModContext* ctx,
                                        const ArkHostAPI* host,
                                        const ArkModMetadata** out_meta) {
    if (!ctx || !host || !out_meta ||
        !ARK_API_HAS_FIELD(host, ArkHostAPI, unsubscribe_binary_event) ||
        !host->import_mod_api || !host->export_mod_api || !host->unexport_mod_api ||
        !host->subscribe_binary_event || !host->unsubscribe_binary_event) {
        return false;
    }

    auto inst = std::make_unique<ark_scenecontrol_ext::StandaloneScenecontrolExtension>();
    ark_scenecontrol_ext::g_ext.publish(inst.get());
    if (!inst->init(ctx, host)) {
        ark_scenecontrol_ext::g_ext.close_and_wait();
        return false;
    }
    ark_scenecontrol_ext::g_owned_ext = std::move(inst);
    *out_meta = &ark_scenecontrol_ext::kMetadata;
    return true;
}

ARK_SDK_PLUGIN_EXPORT void ark_mod_shutdown(void) {
    auto inst = std::move(ark_scenecontrol_ext::g_owned_ext);
    ark_scenecontrol_ext::g_ext.close_and_wait();
    if (inst) {
        inst->shutdown();
    }
}
