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
#include "sc_fonts.hpp"
#include "ark_live_catalog_api.h"
#include "core/sc_json_reader.hpp"

#include <algorithm>
#include <cmath>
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

std::string utf8_path(const fs::path& path) {
    const auto u8 = path.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

bool read_palette(std::string_view json, int32_t difficulty, std::vector<ArkArcColorEntry>& out) {
    MiniVal root;
    if (!MiniParser(json).parse(root, nullptr)) return false;
    const auto* diffs = root.find("difficulties");
    if (!diffs || !diffs->is_arr()) return true;
    for (const auto& diff : std::get<MiniArr>(diffs->v)) {
        const auto* rc = diff.find("ratingClass");
        if (!rc || !rc->is_num() || std::get<double>(rc->v) != difficulty) continue;
        const auto* colors = diff.find("ark_arc_palette");
        const auto* alpha = diff.find("ark_arc_palette_alpha");
        if (!colors) return true;
        if (!colors->is_arr() || (alpha && !alpha->is_arr())) return false;
        const auto& rgb = std::get<MiniArr>(colors->v);
        const auto* a = alpha ? &std::get<MiniArr>(alpha->v) : nullptr;
        if (rgb.size() % 2 || (a && a->size() != rgb.size())) return false;
        const auto valid = [](const MiniVal& item, double limit) {
            if (!item.is_num()) return false;
            const double v = std::get<double>(item.v);
            return v >= 0 && v <= limit && v == std::floor(v);
        };
        for (size_t i = 0; i < rgb.size() && out.size() < ARK_ARC_PALETTE_MAX_ENTRIES; i += 2) {
            uint32_t rgba[2]{};
            for (size_t k = i; k < i + 2; ++k) {
                if (!valid(rgb[k], 16777215) || (a && !valid((*a)[k], 255))) return false;
                rgba[k - i] = (static_cast<uint32_t>(std::get<double>(rgb[k].v)) << 8) |
                    (a ? static_cast<uint32_t>(std::get<double>((*a)[k].v)) : 255u);
            }
            out.push_back({static_cast<int32_t>(i / 2), rgba[0], rgba[1],
                ARK_ARC_COLOR_FLAG_HAS_HIGH | ARK_ARC_COLOR_FLAG_HAS_LOW |
                (a ? ARK_ARC_COLOR_FLAG_HAS_ALPHA : 0u)});
        }
        break;
    }
    return true;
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
        // Cocos' TTF loader expects a path. Keep the packaged faces and
        // their license together in this extension's private cache.
        const auto install = [&](const char* name, const auto& bytes) -> std::string {
            const auto path = cdir / name;
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            out.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
            out.close();
            return out ? utf8_path(path) : std::string{};
        };
        if (!ec && !install("Saira-OFL.txt", kFontSairaOFL).empty() &&
            !install("Noto-SourceCodePro-OFL.txt", kFontNotoSourceCodeProOFL).empty() &&
            !install("LiberationSans-OFL.txt", kFontLiberationSansOFL).empty()) {
            layer_runtime_.set_default_fonts(install("Saira-Regular.ttf", kFontSairaRegular),
                                             install("Saira-Medium.ttf", kFontSairaMedium),
                                             install("NotoSans-Regular.ttf", kFontNotoSansRegular),
                                             install("NotoSans-Bold.ttf", kFontNotoSansBold),
                                             install("SourceCodePro-Regular.otf", kFontSourceCodeProRegular),
                                             install("LiberationSans.ttf", kFontLiberationSans));
        }
    }

    platform_ = sdk_.platform();
    if (!platform_) {
        platform_ = sdk_.import_api<ArkPlatformBridgeAPI>(
            ARK_PLATFORM_BRIDGE_API_MOD_ID, ARK_PLATFORM_BRIDGE_API_NAME, 0x00010000u);
    }
    ensure_visual_apis_imported();

    chart_api_ = sdk_.import_api<ArkChartPipelineAPI>(
        ARK_CHART_PIPELINE_API_MOD_ID, ARK_CHART_PIPELINE_API_NAME, ARK_CHART_PIPELINE_API_VERSION);
    if (!chart_api_) {
        chart_api_ = sdk_.import_api<ArkChartPipelineAPI>(
            ARK_CHART_PIPELINE_API_MOD_ID, ARK_CHART_PIPELINE_API_NAME, 0x00010002u);
    }
    if (chart_api_ && ARK_API_HAS_FIELD(chart_api_, ArkChartPipelineAPI, register_aff_source_preprocessor)
        && chart_api_->register_aff_source_preprocessor) {
        chart_hook_ = chart_api_->register_aff_source_preprocessor(kMetadata.id, 1000,
            [](const ArkAffSourceInfo* info, const char* data, size_t len, ArkAffWriteFn write,
               void* writer_ctx, void* ud) -> bool {
                if (!info || info->struct_size < sizeof(*info) || !data || !write) return false;
                auto self = g_ext.acquire_callback(ud);
                return self && self->prepare_chart(*info, {data, len}, write, writer_ctx);
            }, g_ext.callback_token());
    }

    if (chart_api_ && ARK_API_HAS_FIELD(chart_api_, ArkChartPipelineAPI, register_logic_post_build)
        && chart_api_->register_logic_post_build) {
        logic_post_hook_ = chart_api_->register_logic_post_build(kMetadata.id, 1000,
            [](void* logic_chart, void*, uint32_t, void* ud) {
                auto self = g_ext.acquire_callback(ud);
                if (self) self->on_logic_post_build_wide_arctaps(logic_chart);
            }, g_ext.callback_token());
    }
    if (chart_api_ && ARK_API_HAS_FIELD(chart_api_, ArkChartPipelineAPI, register_chart_destroy)
        && chart_api_->register_chart_destroy) {
        chart_destroy_hook_ = chart_api_->register_chart_destroy(kMetadata.id,
            [](void* logic_chart, void* ud) {
                auto self = g_ext.acquire_callback(ud);
                if (self) self->on_logic_chart_destroyed(logic_chart);
            }, g_ext.callback_token());
    }
    input_pipeline_api_ = sdk_.import_api<ArkInputPipelineAPI>(
        ARK_INPUT_PIPELINE_API_MOD_ID, ARK_INPUT_PIPELINE_API_NAME, ARK_INPUT_PIPELINE_API_VERSION);

    auto sub_exit = sdk_.on_binary_event(
        ARK_GAMEPLAY_TOPIC_EXIT,
        [](const ArkModBinaryEvent* ev, void* ud) {
            if (ark::sdk::decode_binary_event<ArkGameplayExitEvent, ARK_GAMEPLAY_TAG_EXIT>(ev)) {
                if (auto self = g_ext.acquire_callback(ud)) self->on_gameplay_teardown();
            }
        },
        g_ext.callback_token());
    if (sub_exit) subs_.add(std::move(sub_exit));

    auto sub_active_exit = sdk_.on_binary_event(
        ARK_GAMEPLAY_TOPIC_ACTIVE_EXIT,
        [](const ArkModBinaryEvent* ev, void* ud) {
            if (ark::sdk::decode_binary_event<ArkGameplayActiveSceneEvent, ARK_GAMEPLAY_TAG_ACTIVE_EXIT>(ev)) {
                if (auto self = g_ext.acquire_callback(ud)) self->on_gameplay_teardown();
            }
        },
        g_ext.callback_token());
    if (sub_active_exit) subs_.add(std::move(sub_active_exit));

    auto sub_frame = sdk_.on_binary_event(
        ARK_GAMEPLAY_TOPIC_FRAME,
        [](const ArkModBinaryEvent* ev, void* ud) {
            if (ark::sdk::decode_binary_event<ArkGameplayFrameEvent, ARK_GAMEPLAY_TAG_FRAME>(ev)) {
                if (auto self = g_ext.acquire_callback(ud)) self->on_gameplay_frame_tick();
            }
        },
        g_ext.callback_token());
    if (sub_frame) subs_.add(std::move(sub_frame));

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

void StandaloneScenecontrolExtension::ensure_visual_apis_imported() noexcept {
    if (!audio_api_) {
        audio_api_ = sdk_.import_api<ArkAudioAPI>(
            ARK_AUDIO_API_MOD_ID, ARK_AUDIO_API_NAME, 0x00010000u);
        if (audio_api_) fft_adapter_.bind_host_api(sdk_.ctx(), audio_api_);
    }
    if (!visuals_api_) {
        visuals_api_ = sdk_.import_api<ArkGameplayVisualsAPI>(
            ARK_GAMEPLAY_VISUALS_API_MOD_ID, ARK_GAMEPLAY_VISUALS_API_NAME, 0x00010000u);
        if (visuals_api_) camera_adapter_.bind_host_api(sdk_.ctx(), visuals_api_);
    }
    if (!media_api_) {
        media_api_ = sdk_.import_api<ArkGraphicsMediaAPI>(
            ARK_GRAPHICS_MEDIA_API_MOD_ID, ARK_GRAPHICS_MEDIA_API_NAME, 0x00010000u);
    }
    if (!graphics_post_api_) {
        graphics_post_api_ = sdk_.import_api<ArkGraphicsPostAPI>(
            ARK_GRAPHICS_POST_API_MOD_ID, ARK_GRAPHICS_POST_API_NAME, 0x00010000u);
    }
    if (!ui_api_) {
        ui_api_ = sdk_.import_api<ArkUiTreeAPI>(
            ARK_UI_TREE_API_MOD_ID, ARK_UI_TREE_API_NAME, 0x00010000u);
    }
    if (!notegroup_api_) {
        notegroup_api_ = sdk_.import_api<ArkNoteGroupRenderAPI>(
            ARK_NOTE_GROUP_RENDER_API_MOD_ID, ARK_NOTE_GROUP_RENDER_API_NAME, 0x00010000u);
        if (notegroup_api_) notegroup_adapter_.bind_host_api(sdk_.ctx(), notegroup_api_);
    }
    if (!input_judge_api_) {
        input_judge_api_ = sdk_.import_api<ArkInputJudgeExtAPI>(
            ARK_INPUT_JUDGE_EXT_API_MOD_ID, ARK_INPUT_JUDGE_EXT_API_NAME, ARK_INPUT_JUDGE_EXT_API_VERSION);
        if (input_judge_api_) input_judge_adapter_.bind_host_api(sdk_.ctx(), input_judge_api_);
    }
    if (visuals_api_ || graphics_post_api_ || ui_api_) {
        layer_runtime_.bind_host_apis(sdk_.ctx(), visuals_api_, graphics_post_api_, ui_api_, media_api_);
        post_adapter_.bind_host_apis(sdk_.ctx(), visuals_api_, graphics_post_api_);
        video_bg_controller_.bind_host_apis(sdk_.ctx(), visuals_api_, notegroup_api_, &notegroup_adapter_);
        legacy_specialscene_.bind_host_apis(sdk_.ctx(), visuals_api_, media_api_, graphics_post_api_);
    }
}

void StandaloneScenecontrolExtension::shutdown() {
    if (chart_hook_ && chart_api_ && chart_api_->unregister_callback)
        chart_api_->unregister_callback(kMetadata.id, chart_hook_);
    if (logic_post_hook_ && chart_api_ && chart_api_->unregister_callback)
        chart_api_->unregister_callback(kMetadata.id, logic_post_hook_);
    if (chart_destroy_hook_ && chart_api_ && chart_api_->unregister_callback)
        chart_api_->unregister_callback(kMetadata.id, chart_destroy_hook_);
    chart_hook_ = 0;
    logic_post_hook_ = 0;
    chart_destroy_hook_ = 0;
    chart_api_ = nullptr;
    input_pipeline_api_ = nullptr;
    clear_active();
    subs_.clear();
    if (lua_registered_ && sdk_.lua()) {
        unregister_scenecontrol_lua_namespace(sdk_.ctx(), sdk_.lua());
        lua_registered_ = false;
    }
    api_export_.reset();
    camera_adapter_.bind_host_api(nullptr, nullptr);
    fft_adapter_.bind_host_api(nullptr, nullptr);
    input_judge_adapter_.bind_host_api(nullptr, nullptr);
    notegroup_adapter_.bind_host_api(nullptr, nullptr);
    layer_runtime_.bind_host_apis(nullptr, nullptr, nullptr, nullptr);
    video_bg_controller_.bind_host_apis(nullptr, nullptr, nullptr, nullptr);
    legacy_specialscene_.bind_host_apis(nullptr, nullptr, nullptr, nullptr);
    post_adapter_.bind_host_apis(nullptr, nullptr, nullptr);
    audio_api_ = nullptr;
    visuals_api_ = nullptr;
    media_api_ = nullptr;
    graphics_post_api_ = nullptr;
    ui_api_ = nullptr;
    notegroup_api_ = nullptr;
    input_judge_api_ = nullptr;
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
    }
    copy_cstr(st.active_source_id, sizeof(st.active_source_id), active_source_id_);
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

std::string StandaloneScenecontrolExtension::import_arcpkg_manifest(
    std::string_view archive_path, std::string_view output_root,
    std::string_view options_json) const {
    ArcCreateImportOptions opts;
    opts.write_source_archive = false;
    if (!options_json.empty()) {
        MiniVal root;
        if (MiniParser(options_json).parse(root, nullptr) && root.is_obj()) {
            if (const auto* w = root.find("write_source_archive"); w && w->is_bool()) {
                opts.write_source_archive = std::get<bool>(w->v);
            }
            if (const auto* ids = root.find("level_identifiers"); ids && ids->is_arr()) {
                for (const auto& item : std::get<MiniArr>(ids->v)) {
                    if (item.is_str() && !std::get<std::string>(item.v).empty()) {
                        opts.level_identifiers.push_back(std::get<std::string>(item.v));
                    }
                }
            }
        }
    }
    const ArcCreateImportResult res = ArcCreatePackageImporter::import_package(
        std::string(archive_path), std::string(output_root), make_zip_ops(), opts);
    return build_arcpkg_manifest_json(res);
}

bool StandaloneScenecontrolExtension::lower_arccreate_aff(
    std::string_view aff_text, std::string_view song_dir,
    std::string* out_native_aff, std::string* out_err) const {
    AcAffParseOptions opts;
    opts.base_dir = std::string(song_dir);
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
    activate(std::string(source_id), std::move(graph), std::nullopt, mask);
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
    std::optional<AcAffCompileResult> aff;
    if (!aff_text.empty()) {
        auto root = path_from_utf8(scenecontrol_dir).lexically_normal();
        if (root.filename().empty()) root = root.parent_path();
        if (root.filename() == "Scenecontrol") root = root.parent_path();
        AcAffParseOptions parse;
        parse.base_dir = utf8_path(root);
        aff = ArcCreateAffCompiler::compile(aff_text, parse);
        if (!aff->ok) {
            if (out_err) *out_err = aff->error;
            return false;
        }
        opts.aff_events = aff->scenecontrol_events;
        opts.document = aff->document;
    }

    auto compiled = ark_scenecontrol::ScenecontrolLuaCompiler::compile(opts);
    if (!compiled.ok) {
        if (out_err) *out_err = std::move(compiled.error);
        return false;
    }

    const uint32_t mask = (available_context == 0u) ? ark_scenecontrol::SC_CTX_ALL : available_context;
    if (export_sc_json && out_json) *out_json = std::move(compiled.exported_json);
    activate(std::string(source_id), std::move(compiled.graph), std::move(aff), mask);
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

void StandaloneScenecontrolExtension::log_callback_exception(const char* where, const char* what) noexcept {
    try {
        std::string msg = "Uncaught C++ exception in ";
        msg += (where ? where : "callback");
        msg += ": ";
        msg += (what ? what : "unknown");
        sdk_.log(ARK_LOG_ERROR, kMetadata.id, msg);
    } catch (...) {
    }
}

bool StandaloneScenecontrolExtension::prepare_chart(const ArkAffSourceInfo& info, std::string_view text,
                                                     ArkAffWriteFn writer, void* writer_ctx) {
    try {
        return prepare_chart_impl(info, text, writer, writer_ctx);
    } catch (const std::exception& e) {
        log_callback_exception("prepare_chart", e.what());
        clear_active();
        return false;
    } catch (...) {
        log_callback_exception("prepare_chart", "non-standard exception");
        clear_active();
        return false;
    }
}

bool StandaloneScenecontrolExtension::prepare_chart_impl(const ArkAffSourceInfo& info, std::string_view text,
                                                          ArkAffWriteFn writer, void* writer_ctx) {
    const std::string_view origin(info.origin ? info.origin : "");
    if (origin != "native_parse" && origin != "rebuild") return false;
    auto rollback_on_failure = [&](const AcChartBuildReport& rep) {
        {
            std::lock_guard lock(mutex_);
            last_build_report_ = rep;
        }
        if (origin == "native_parse") {
            clear_active();
            std::lock_guard lock(mutex_);
            last_build_report_ = rep;
        }
    };
    const std::string id(info.song_id ? info.song_id : "");
    std::string path(info.aff_path ? info.aff_path : "");
    if (path.empty() && !id.empty() && info.difficulty >= 0) {
        const auto* catalog = sdk_.import_api<ArkLiveCatalogAPI>(
            ARK_LIVE_CATALOG_API_MOD_ID, ARK_LIVE_CATALOG_API_NAME, ARK_LIVE_CATALOG_API_VERSION);
        ArkSongRef ref{};
        ArkResolvedSong song{};
        ref.struct_size = sizeof(ref);
        song.struct_size = sizeof(song);
        ref.difficulty = info.difficulty;
        copy_cstr(ref.song_id, sizeof(ref.song_id), id);
        if (catalog && catalog->resolve_song_ref && id.size() < sizeof(ref.song_id) &&
            catalog->resolve_song_ref(&ref, &song) == ARK_CATALOG_OK && song.found)
            path = song.aff_path;
    }
    if (path.empty() || id.empty() || info.difficulty < 0) {
        AcChartBuildReport rep{};
        rep.origin = std::string(origin);
        rep.song_id = id;
        rep.difficulty = info.difficulty;
        rep.scene_generation = info.scene_generation;
        rep.ok = false;
        rep.rolled_back = true;
        rep.failed_stage = "resolve_song";
        rep.error = "Unable to resolve song path, song_id, or difficulty";
        rollback_on_failure(rep);
        return false;
    }
    const auto aff_path = path_from_utf8(path);
    const auto dir = aff_path.parent_path();
    const auto root = utf8_path(dir);
    const auto stem = utf8_path(aff_path.stem());

    AcChartBuildRequest req{};
    req.origin = origin;
    req.song_id = id;
    req.difficulty = info.difficulty;
    req.scene_generation = info.scene_generation;
    req.song_root = root;
    req.chart_stem = stem;
    req.incoming_aff_text = text;
    req.cache_dir = cache_dir_;
    std::string prev_song_copy;
    {
        std::lock_guard lock(mutex_);
        req.had_active_chart = has_compiled_aff_ || has_active_graph_;
        prev_song_copy = active_source_id_;
        req.prev_generation = active_generation_;
    }
    req.prev_song_id = prev_song_copy;
    if (chart_api_ && ARK_API_HAS_FIELD(chart_api_, ArkChartPipelineAPI, get_build_caps) &&
        chart_api_->get_build_caps) {
        req.host_caps.struct_size = static_cast<uint32_t>(sizeof(req.host_caps));
        req.has_host_caps = chart_api_->get_build_caps(&req.host_caps);
    }
    req.read_song_file = [root](const std::string& rel) {
        return ArcCreateAffCompiler::read_song_file(root, rel);
    };
    req.parse_palette = [](std::string_view songlist_json, int32_t diff,
                           std::vector<ArkArcColorEntry>& out_pal) {
        return read_palette(songlist_json, diff, out_pal);
    };

    AcStagedChartBuild staged{};
    if (!ScChartBuildPlanner::stage_chart_build(req, staged)) {
        rollback_on_failure(staged.report);
        return false;
    }

    if (staged.lower_needed && !writer(staged.aff.native_aff.data(), staged.aff.native_aff.size(), writer_ctx)) {
        staged.report.ok = false;
        staged.report.rolled_back = true;
        staged.report.failed_stage = "emit_compat_aff";
        staged.report.error = "Host AFF writer rejected compatibility lowered AFF";
        rollback_on_failure(staged.report);
        return false;
    }

    {
        std::lock_guard lock(mutex_);
        layer_runtime_.set_song_dir(root);
    }
    const bool has_presentation = staged.graph.has_value();
    activate(staged.song_id, std::move(staged.graph), std::move(staged.aff), ark_scenecontrol::SC_CTX_ALL,
             staged.difficulty, staged.scene_generation, staged.palette, /*from_chart_build=*/true);
    {
        std::lock_guard lock(mutex_);
        last_build_report_ = std::move(staged.report);
        for (const char* vext : {".mp4", ".webm"}) {
            const std::string vid_name = stem + vext;
            std::error_code vec;
            if (!fs::is_regular_file(dir / vid_name, vec) || vec) continue;
            // The AFF reader can run before GameScene exists or while the previous
            // scene still owns the background. Resolve paths here, create nodes later.
            pending_video_resources_.push_back(utf8_path(dir / vid_name));
        }
    }
    return staged.lower_needed || has_presentation;
}

void StandaloneScenecontrolExtension::on_logic_chart_destroyed(void* logic_chart) noexcept {
    if (!logic_chart) return;
    std::lock_guard lock(mutex_);
    (void)note_identity_.clear_for_chart(logic_chart);
    if (applied_wide_spans_.empty()) return;
    const bool owns_any = std::any_of(
        applied_wide_spans_.begin(), applied_wide_spans_.end(),
        [logic_chart](const AppliedWideArctapSpan& e) { return e.logic_chart == logic_chart; });
    if (!owns_any) return;
    std::erase_if(applied_wide_spans_,
                  [logic_chart](const AppliedWideArctapSpan& e) { return e.logic_chart == logic_chart; });
    if (applied_wide_spans_.empty() && input_pipeline_api_ &&
        ARK_API_HAS_FIELD(input_pipeline_api_, ArkInputPipelineAPI, unregister_mod) &&
        input_pipeline_api_->unregister_mod) {
        input_pipeline_api_->unregister_mod(kMetadata.id);
        wide_spans_pending_reapply_ = false;
    }
}

void StandaloneScenecontrolExtension::on_logic_post_build_wide_arctaps(void* logic_chart) noexcept {
    try {
        on_logic_post_build_wide_arctaps_impl(logic_chart);
    } catch (const std::exception& e) {
        log_callback_exception("on_logic_post_build_wide_arctaps", e.what());
    } catch (...) {
        log_callback_exception("on_logic_post_build_wide_arctaps", "non-standard exception");
    }
}

void StandaloneScenecontrolExtension::on_logic_post_build_wide_arctaps_impl(void* logic_chart) {
    if (!logic_chart) return;
    std::lock_guard lock(mutex_);
    if (!chart_api_ || !active_doc_ || !active_session_.valid() || active_doc_->all_arctaps.empty()) {
        return;
    }

    if (!ARK_API_HAS_FIELD(chart_api_, ArkChartPipelineAPI, get_logic_arctap_details) ||
        !chart_api_->get_logic_arctap_details) {
        if (!active_aff_.wide_arctaps.empty()) {
            sdk_.log(ARK_LOG_WARN, kMetadata.id,
                     "Host ArkChartPipelineAPI lacks v1.4 get_logic_arctap_details; refusing heuristic wide ArcTap binding for " +
                     active_source_id_);
        }
        return;
    }

    const size_t total = chart_api_->get_logic_arctap_details(logic_chart, nullptr, 0);
    if (total == 0u || total > 65536u) return;
    std::vector<ArkLogicArcTapDetail> details(total);
    const size_t filled = chart_api_->get_logic_arctap_details(logic_chart, details.data(), details.size());
    details.resize(std::min(total, filled));

    const auto& ignore_mirror = input_judge_adapter_.ignore_mirror_groups();
    const AcIdentityBindSummary summary = note_identity_.bind_logic_arctaps(
        *active_doc_,
        active_session_.session_generation,
        logic_chart,
        details,
        std::span<const uint32_t>(ignore_mirror.data(), ignore_mirror.size()),
        active_source_id_);

    for (const auto& diag : summary.diagnostics) {
        sdk_.log(ARK_LOG_WARN, kMetadata.id,
                 "ArcTap identity bind diagnostic song=" + diag.song_id +
                 " group=" + std::to_string(diag.timing_group) +
                 " event_id=" + std::to_string(diag.event_id) +
                 " parent_arc_id=" + std::to_string(diag.parent_arc_id) +
                 " child_index=" + std::to_string(diag.child_index) +
                 " time_ms=" + std::to_string(diag.time_ms) +
                 " candidates=" + std::to_string(diag.candidate_count) +
                 " reason=" + diag.reason);
    }

    std::vector<AppliedWideArctapSpan> found;
    found.reserve(summary.bound_non_unit_width_count);
    for (const AcBoundArcTap& bound : note_identity_.bound_arctaps()) {
        if (!bound.has_non_unit_width || !bound.logic_arctap) continue;
        if (chart_api_->set_note_arctap_scale_x && bound.metrics.visual_scale_x_px > 0.0f) {
            chart_api_->set_note_arctap_scale_x(
                logic_chart, bound.logic_arctap, bound.metrics.visual_scale_x_px);
        }
        AppliedWideArctapSpan entry{};
        entry.event_id = bound.event_id;
        entry.parent_arc_id = bound.parent_arc_id;
        entry.logic_chart = logic_chart;
        entry.logic_arctap = bound.logic_arctap;
        entry.center_x = bound.world_x;
        entry.half_width_px = bound.metrics.hitbox_half_width_px;
        entry.visual_scale_x_px = bound.metrics.visual_scale_x_px;
        entry.session_generation = bound.session_generation;
        found.push_back(entry);
    }

    if (!found.empty()) {
        applied_wide_spans_ = std::move(found);
        wide_spans_pending_reapply_ = true;
        apply_wide_arctap_spans_locked();
    } else if (!applied_wide_spans_.empty()) {
        if (input_pipeline_api_ && ARK_API_HAS_FIELD(input_pipeline_api_, ArkInputPipelineAPI, unregister_mod)
            && input_pipeline_api_->unregister_mod) {
            input_pipeline_api_->unregister_mod(kMetadata.id);
        }
        applied_wide_spans_.clear();
        wide_spans_pending_reapply_ = false;
    }
}

void StandaloneScenecontrolExtension::apply_wide_arctap_spans_locked() noexcept {
    if (!active_session_.valid() || !input_pipeline_api_ ||
        !ARK_API_HAS_FIELD(input_pipeline_api_, ArkInputPipelineAPI, set_arctap_horizontal_span) ||
        !input_pipeline_api_->set_arctap_horizontal_span) {
        return;
    }
    for (const auto& e : applied_wide_spans_) {
        if (e.logic_arctap && e.session_generation == active_session_.session_generation) {
            (void)input_pipeline_api_->set_arctap_horizontal_span(
                kMetadata.id, e.logic_arctap, e.center_x, e.half_width_px);
        }
    }
}

std::shared_ptr<const AcChartDocument> StandaloneScenecontrolExtension::active_document() const {
    std::lock_guard lock(mutex_);
    return active_doc_;
}

AcChartSessionHandle StandaloneScenecontrolExtension::active_session() const {
    std::lock_guard lock(mutex_);
    return active_session_;
}

AcFrameTimeSnapshot StandaloneScenecontrolExtension::last_frame_time() const {
    std::lock_guard lock(mutex_);
    return last_frame_time_;
}

AcChartBuildReport StandaloneScenecontrolExtension::last_build_report() const {
    std::lock_guard lock(mutex_);
    return last_build_report_;
}

AcIdentityBindSummary StandaloneScenecontrolExtension::last_identity_bind_summary() const {
    std::lock_guard lock(mutex_);
    return note_identity_.last_summary();
}

void StandaloneScenecontrolExtension::activate(std::string id, std::optional<ark_scenecontrol::ScGraph> graph,
                                               std::optional<AcAffCompileResult> aff, uint32_t mask,
                                               int32_t difficulty, uint64_t generation,
                                               std::span<const ArkArcColorEntry> palette,
                                               bool from_chart_build) {
    std::lock_guard lock(mutex_);
    ensure_visual_apis_imported();
    const bool is_manual_supplement = !from_chart_build && difficulty < 0 && generation == 0;
    const bool same = is_manual_supplement
        ? (!id.empty() && id == active_source_id_)
        : (id == active_source_id_ && difficulty == active_difficulty_ && generation == active_generation_);
    std::vector<ArkArcColorEntry> effective_palette(palette.begin(), palette.end());
    int32_t effective_difficulty = difficulty;
    uint64_t effective_generation = generation;
    const bool preserve_awaiting = same && is_manual_supplement && awaiting_first_frame_;
    if (same) {
        if (!aff && has_compiled_aff_) aff.emplace(std::move(active_aff_));
        if (is_manual_supplement) {
            effective_difficulty = active_difficulty_;
            effective_generation = active_generation_;
            if (effective_palette.empty() && !active_palette_.empty()) {
                effective_palette = active_palette_;
            }
        }
    }
    clear_active_locked();
    const uint64_t next_gen = next_session_generation_++;
    active_source_id_ = std::move(id);
    active_generation_ = effective_generation;
    active_difficulty_ = effective_difficulty;
    awaiting_first_frame_ = from_chart_build || preserve_awaiting;
    active_palette_ = std::move(effective_palette);
    has_compiled_aff_ = aff.has_value();
    if (aff) {
        active_aff_ = std::move(*aff);
        active_doc_ = active_aff_.document;
        if (active_doc_) {
            active_timeline_.build(*active_doc_);
        }
        camera_adapter_.bind_aff_cameras(active_aff_.camera_events);
    }
    active_session_ = AcChartSessionHandle{
        next_gen,
        0u,
        active_doc_ ? active_doc_->content_fingerprint : 0u,
    };
    has_active_graph_ = graph.has_value();
    if (graph) {
        active_graph_ = std::move(*graph);
        active_caps_ = active_graph_.apply_available_context(mask);
        (void)fft_adapter_.bind_graph(&active_graph_);
        (void)layer_runtime_.bind_graph(&active_graph_);
        reported_layer_diagnostics_ = 0;
        (void)post_adapter_.bind_graph(&active_graph_);
    }
    auto* bound = has_active_graph_ ? &active_graph_ : nullptr;
    camera_adapter_.bind_graph(bound);
    notegroup_adapter_.set_arc_palette_entries(active_palette_);
    notegroup_adapter_.prepare(has_compiled_aff_ ? &active_aff_ : nullptr, bound, 1u, false);
    if (!active_palette_.empty()) {
        notegroup_adapter_.stage_build_palette(active_source_id_, active_difficulty_, active_generation_);
    }
    input_judge_adapter_.prepare(has_compiled_aff_ ? &active_aff_ : nullptr, bound, 1u);
    if (!input_judge_adapter_.ignore_mirror_groups().empty()) {
        (void)input_judge_adapter_.stage_build_ignore_mirror(
            active_source_id_, active_difficulty_, active_generation_);
    }
}

void StandaloneScenecontrolExtension::on_gameplay_frame_tick() noexcept {
    try {
        on_gameplay_frame_tick_impl();
    } catch (const std::exception& e) {
        log_callback_exception("on_gameplay_frame_tick", e.what());
        clear_active();
    } catch (...) {
        log_callback_exception("on_gameplay_frame_tick", "non-standard exception");
        clear_active();
    }
}

void StandaloneScenecontrolExtension::on_gameplay_frame_tick_impl() {
    std::lock_guard lock(mutex_);
    if (!has_active_graph_ && !has_compiled_aff_) return;
    if (wide_spans_pending_reapply_ && !applied_wide_spans_.empty()) {
        apply_wide_arctap_spans_locked();
        wide_spans_pending_reapply_ = false;
    }
    ensure_visual_apis_imported();
    if (!visuals_api_ || !visuals_api_->get_source_time_snapshot || !sdk_.ctx()) return;

    ArkSourceTimeSnapshot snap{};
    snap.struct_size = static_cast<uint32_t>(sizeof(snap));
    if (visuals_api_->get_source_time_snapshot(sdk_.ctx(), &snap) != ARK_GAMEPLAY_VISUALS_OK) {
        return;
    }

    if (active_generation_ && snap.scene_generation && active_generation_ != snap.scene_generation) return;
    if (active_difficulty_ >= 0 && !active_generation_) active_generation_ = snap.scene_generation;
    constexpr unsigned max_video_attempts = 6;
    if (!video_bg_controller_.is_active() && !pending_video_resources_.empty() &&
        video_attempts_ < max_video_attempts) {
        if (video_retry_frames_ > 0) {
            --video_retry_frames_;
        } else {
            ++video_attempts_;
            for (const auto& resource : pending_video_resources_) {
                if (video_bg_controller_.attach(resource, 0)) break;
            }
            if (!video_bg_controller_.is_active()) {
                if (video_attempts_ == 1 || video_attempts_ == max_video_attempts) {
                    sdk_.log(ARK_LOG_WARN, kMetadata.id, video_attempts_ == 1
                        ? "Video background unavailable, retrying on the active scene"
                        : "Video background unavailable after retries, retaining static background");
                }
                video_retry_frames_ = 15;
            }
        }
    }
    awaiting_first_frame_ = false;
    notegroup_adapter_.set_player_forced_theme((snap.flags & ARK_SOURCE_TIME_FLAG_FORCED_THEME) != 0);
    const bool mirror = (snap.flags & ARK_SOURCE_TIME_FLAG_MIRROR) != 0;
    const float global_drop_rate = snap.drop_rate * kDropRateScalar;
    const bool discontinuity = pending_discontinuity_ || ((snap.flags & ARK_SOURCE_TIME_FLAG_DISCONTINUITY) != 0);
    pending_discontinuity_ = false;
    if (snap.screen_width > 1.0f && snap.screen_height > 1.0f) {
        camera_adapter_.configure_aspect(snap.screen_width / snap.screen_height);
    }

    const bool paused = (snap.flags & ARK_SOURCE_TIME_FLAG_PAUSED) != 0;
    float bgm_rate = 1.0f;
    if (audio_api_ && audio_api_->get_rate_status) {
        ArkAudioRateStatus rst{};
        rst.struct_size = static_cast<uint32_t>(sizeof(rst));
        if (audio_api_->get_rate_status(sdk_.ctx(), &rst) == ARK_AUDIO_OK) {
            const float candidate = rst.has_applied_rate ? rst.applied_rate : rst.requested_rate;
            if (candidate > 0.0f) bgm_rate = candidate;
        }
    }
    double dsp_ms = 0.0;
    const bool has_dsp = (!paused && !discontinuity && fft_adapter_.query_bgm_dsp_time_ms(&dsp_ms));
    const AcFrameTimeSnapshot frame_time = AcFrameTimeSnapshot::build(AcFrameTimeInput{
        snap.source_ms,
        active_doc_ ? active_doc_->audio_offset : (has_compiled_aff_ ? active_aff_.audio_offset : 0),
        snap.global_offset_ms,
        bgm_rate,
        has_dsp,
        dsp_ms,
        15.0,
        paused,
        discontinuity,
        mirror,
    });
    last_frame_time_ = frame_time;

    if (has_active_graph_) {
        if (discontinuity) {
            fft_adapter_.reset_smoothing();
        }
        const double effective_timing_ms = frame_time.scenecontrol_timing_ms();
        ark_scenecontrol::ScContext ctx{};
        ctx.timing = effective_timing_ms;
        ctx.score = static_cast<double>(snap.score);
        ctx.combo = static_cast<double>(snap.combo);
        ctx.drop_rate = static_cast<double>(global_drop_rate);
        if (!active_timeline_.empty()) {
            const AcTimingSample base_ts = active_timeline_.sample_at(0, effective_timing_ms);
            ctx.bpm = static_cast<double>(base_ts.bpm);
            ctx.divisor = static_cast<double>(base_ts.divisor);
            ctx.floor = base_ts.floor_position;
        } else {
            ctx.bpm = static_cast<double>(snap.current_bpm);
            ctx.divisor = static_cast<double>(snap.current_divisor);
        }
        ctx.global_offset = static_cast<double>(snap.global_offset_ms);
        ctx.screen_width = static_cast<double>(snap.screen_width);
        ctx.screen_height = static_cast<double>(snap.screen_height);
        ctx.is_16_by_9 = (snap.screen_height > 0.0f && (snap.screen_width / snap.screen_height) >= 1.75f) ? 1.0 : 0.0;
        ctx.is_mirror_on = mirror ? 1.0 : 0.0;
        struct TimingBridge {
            const ArkModContext* mod_ctx;
            const ArkGameplayVisualsAPI* api;
            ScFftAdapter* fft;
            const AcChartTimeline* timeline;
        } tb{sdk_.ctx(), visuals_api_, &fft_adapter_, active_timeline_.empty() ? nullptr : &active_timeline_};
        ctx.userdata = &tb;
        if (fft_adapter_.requires_fft()) {
            ctx.fft_at = [](void* ud, int32_t bmin, int32_t bmax, double min_v, double max_v,
                            double smooth, double scalar, double t_ms) -> double {
                auto* b = static_cast<TimingBridge*>(ud);
                return (b && b->fft)
                           ? b->fft->eval_fft_channel(bmin, bmax, min_v, max_v, smooth, scalar, t_ms)
                           : min_v;
            };
        }
        ctx.bpm_at = [](void* ud, int32_t tg, double t) -> double {
            const auto* b = static_cast<const TimingBridge*>(ud);
            if (b && b->timeline) return static_cast<double>(b->timeline->bpm_at(tg, t));
            ArkTimingQueryResult r{};
            r.struct_size = static_cast<uint32_t>(sizeof(r));
            if (b && b->api && b->api->query_timing && tg >= 0 &&
                b->api->query_timing(b->mod_ctx, static_cast<uint32_t>(tg), t, &r) == ARK_GAMEPLAY_VISUALS_OK) {
                return static_cast<double>(r.bpm);
            }
            return 120.0;
        };
        ctx.divisor_at = [](void* ud, int32_t tg, double t) -> double {
            const auto* b = static_cast<const TimingBridge*>(ud);
            if (b && b->timeline) return static_cast<double>(b->timeline->divisor_at(tg, t));
            ArkTimingQueryResult r{};
            r.struct_size = static_cast<uint32_t>(sizeof(r));
            if (b && b->api && b->api->query_timing && tg >= 0 &&
                b->api->query_timing(b->mod_ctx, static_cast<uint32_t>(tg), t, &r) == ARK_GAMEPLAY_VISUALS_OK) {
                return static_cast<double>(r.divisor);
            }
            return 4.0;
        };
        ctx.floor_at = [](void* ud, int32_t tg, double t) -> double {
            const auto* b = static_cast<const TimingBridge*>(ud);
            if (b && b->timeline) return b->timeline->floor_position_at(tg, t);
            ArkTimingQueryResult r{};
            r.struct_size = static_cast<uint32_t>(sizeof(r));
            if (b && b->api && b->api->query_timing && tg >= 0 &&
                b->api->query_timing(b->mod_ctx, static_cast<uint32_t>(tg), t, &r) == ARK_GAMEPLAY_VISUALS_OK) {
                return r.floor_position;
            }
            return 0.0;
        };
        ctx.discontinuity = discontinuity;
        input_judge_adapter_.prepare_frame_context(ctx, frame_time.judgement_timing_ms(), discontinuity, &active_graph_);
        if (!active_graph_.sample(ctx)) return;
    }

    if (input_judge_adapter_.has_work()) {
        (void)input_judge_adapter_.sample_and_push(
            has_active_graph_ ? &active_graph_ : nullptr,
            discontinuity);
    }

    if (camera_adapter_.has_work()) {
        (void)camera_adapter_.update_and_push(
            has_active_graph_ ? &active_graph_ : nullptr,
            frame_time.chart_timing_i32(),
            mirror,
            discontinuity,
            snap.has_held_arc != 0,
            snap.held_arc_x);
    }
    if (notegroup_adapter_.has_work()) {
        (void)notegroup_adapter_.sample_and_push(
            has_active_graph_ ? &active_graph_ : nullptr,
            discontinuity, mirror, global_drop_rate);
    }
    if (has_active_graph_ && layer_runtime_.has_work()) {
        ScViewportMetrics vp = ScViewportMetrics::make_16_by_9(
            snap.design_width > 1.0f ? snap.design_width : (snap.screen_width > 1.0f ? snap.screen_width : 1280.0f),
            snap.design_height > 1.0f ? snap.design_height : (snap.screen_height > 1.0f ? snap.screen_height : 720.0f));
        vp.surface_width = snap.screen_width;
        vp.surface_height = snap.screen_height;
        layer_runtime_.set_viewport(vp);
        layer_runtime_.set_pause_menu_suspended(paused);
        (void)layer_runtime_.update_frame(&active_graph_, discontinuity);
        const auto& issues = layer_runtime_.diagnostics();
        while (reported_layer_diagnostics_ < issues.size()) {
            const auto& issue = issues[reported_layer_diagnostics_++];
            sdk_.log(ARK_LOG_WARN, kMetadata.id,
                     "SceneControl node " + std::to_string(issue.node_id) + " (" + issue.controller_type +
                     ") " + issue.message);
        }
    }
    if (video_bg_controller_.is_active()) {
        bool vbg_vis = true;
        uint32_t vbg_rgba = 0xFFFFFFFFu;
        (void)layer_runtime_.video_bg_visual_state(vbg_vis, vbg_rgba);
        if (!video_bg_controller_.sync_frame(
                frame_time.video_timing_ms(), frame_time.playback_rate, paused, discontinuity, vbg_vis, vbg_rgba)) {
            sdk_.log(ARK_LOG_WARN, kMetadata.id, "Video sync failed, restoring static background");
            video_bg_controller_.release();
            video_retry_frames_ = 15;
        }
    }
    if (legacy_specialscene_.is_song_active()) {
        (void)legacy_specialscene_.tick_song(frame_time.chart_timing_i32());
    }
    if (has_active_graph_ && post_adapter_.has_work()) {
        (void)post_adapter_.update_frame(&active_graph_, discontinuity);
    }
}

void StandaloneScenecontrolExtension::on_gameplay_teardown() noexcept {
    std::lock_guard lock(mutex_);
    // On Retry, GameScene::create prepares the incoming chart before the old GameScene fires onExit.
    if (awaiting_first_frame_) return;
    clear_active_locked();
}

bool StandaloneScenecontrolExtension::sample_active(
    double timing_ms, double score, double combo,
    double bpm, bool is_mirror_on) noexcept {
    std::lock_guard lock(mutex_);
    if (!has_active_graph_ && !has_compiled_aff_) return false;
    awaiting_first_frame_ = false;
    const bool disc = pending_discontinuity_;
    pending_discontinuity_ = false;
    bool ok = true;
    if (has_active_graph_) {
        if (disc) fft_adapter_.reset_smoothing();
        ark_scenecontrol::ScContext ctx{};
        ctx.timing = timing_ms;
        ctx.score = score;
        ctx.combo = combo;
        ctx.bpm = bpm;
        ctx.drop_rate = kDefaultDropRate;
        ctx.is_mirror_on = is_mirror_on ? 1.0 : 0.0;
        if (fft_adapter_.requires_fft()) {
            ctx.userdata = &fft_adapter_;
            ctx.fft_at = &ScFftAdapter::sc_context_fft_callback;
        }
        ctx.discontinuity = disc;
        input_judge_adapter_.prepare_frame_context(ctx, timing_ms, disc, &active_graph_);
        ok = active_graph_.sample(ctx);
    }
    if (ok) {
        auto* graph_ptr = has_active_graph_ ? &active_graph_ : nullptr;
        if (input_judge_api_ && input_judge_adapter_.has_work()) {
            (void)input_judge_adapter_.sample_and_push(graph_ptr, disc);
        }
        if (visuals_api_ && camera_adapter_.has_work()) {
            (void)camera_adapter_.update_and_push(
                graph_ptr, static_cast<int32_t>(timing_ms), is_mirror_on, disc, false, 0.0f);
        }
        if (notegroup_api_ && notegroup_adapter_.has_work()) {
            ok = notegroup_adapter_.sample_and_push(graph_ptr, disc, is_mirror_on) == ARK_NOTE_GROUP_OK;
        }
        if (has_active_graph_ && (visuals_api_ || graphics_post_api_) && layer_runtime_.has_work()) {
            (void)layer_runtime_.update_frame(&active_graph_, disc);
        }
        if (has_active_graph_ && graphics_post_api_ && post_adapter_.has_work()) {
            (void)post_adapter_.update_frame(&active_graph_, disc);
        }
    }
    return ok;
}

void StandaloneScenecontrolExtension::reset_active(bool reset_random) noexcept {
    std::lock_guard lock(mutex_);
    pending_discontinuity_ = true;
    fft_adapter_.reset_smoothing();
    if (!has_active_graph_) return;
    active_graph_.reset_triggers();
    if (reset_random) active_graph_.reset_random();
}

void StandaloneScenecontrolExtension::clear_active() noexcept {
    std::lock_guard lock(mutex_);
    clear_active_locked();
}

void StandaloneScenecontrolExtension::clear_active_locked() noexcept {
    active_generation_ = 0;
    active_difficulty_ = -1;
    awaiting_first_frame_ = false;
    active_palette_.clear();
    pending_video_resources_.clear();
    video_attempts_ = video_retry_frames_ = 0;
    video_bg_controller_.release();
    legacy_specialscene_.end_song();
    camera_adapter_.reset_state();
    fft_adapter_.reset_all();
    input_judge_adapter_.reset_all();
    notegroup_adapter_.reset_all();
    layer_runtime_.reset_all();
    post_adapter_.reset_all();
    if (!applied_wide_spans_.empty() && input_pipeline_api_
        && ARK_API_HAS_FIELD(input_pipeline_api_, ArkInputPipelineAPI, unregister_mod)
        && input_pipeline_api_->unregister_mod) {
        input_pipeline_api_->unregister_mod(kMetadata.id);
    }
    applied_wide_spans_.clear();
    wide_spans_pending_reapply_ = false;
    has_active_graph_ = false;
    has_compiled_aff_ = false;
    pending_discontinuity_ = true;
    active_session_ = AcChartSessionHandle{};
    active_doc_.reset();
    active_timeline_.clear();
    note_identity_.clear();
    last_frame_time_ = AcFrameTimeSnapshot{};
    active_source_id_.clear();
    active_graph_ = ark_scenecontrol::ScGraph{};
    active_caps_ = ark_scenecontrol::ScCapabilityReport{};
    active_aff_ = AcAffCompileResult{};
}

void StandaloneScenecontrolExtension::unregister_mod(std::string_view mod_id) noexcept {
    std::lock_guard lock(mutex_);
    if ((has_active_graph_ || has_compiled_aff_) && !mod_id.empty() && active_source_id_ == mod_id) {
        clear_active_locked();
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
