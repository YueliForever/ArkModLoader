#include "support/test_assert.hpp"
#include "support/test_files.hpp"
#include "support/test_nodes.hpp"
#include "support/test_runtime_config.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "anomaly_service/specialscene_manifest.hpp"
#include "ark/core/activation.hpp"
#include "ark/core/loader.hpp"
#include "ark/core/mod_bus.hpp"
#include "ark_audio_api.h"
#include "ark_gameplay_visuals_api.h"
#include "ark_graphics_media_api.h"
#include "ark_graphics_post_api.h"
#include "ark_note_group_render_api.h"
#include "ark_ui_tree_api.h"
#include "audio_service/audio_c_abi.hpp"
#include "audio_service/fmod_audio_service.hpp"
#include "gameplay_service/gameplay_context.hpp"
#include "gameplay_service/gameplay_visuals_service.hpp"
#include "graphics_service/graphics_media_service.hpp"
#include "graphics_service/graphics_post_service.hpp"
#include "host/runtime_host.hpp"
#include "note_pipeline/note_group_render_service.hpp"
#include "sandbox_service/online_sync_isolator.hpp"
#include "ui_service/cocos_bridge.hpp"

extern "C" {
uint32_t ark_c11_phase2_visuals_abi_smoke_check(const ArkGameplayVisualsAPI* visuals_api,
                                                const ArkNoteGroupRenderAPI* notegroup_api);
uint32_t ark_c11_phase3_graphics_post_abi_smoke_check(const ArkGraphicsPostAPI* post_api);
uint32_t ark_c11_phase4_audio_fft_abi_smoke_check(const ArkAudioAPI* audio_api);
int ark_test_cpp_p2_visuals_and_notegroup(const ArkHostAPI* host, const ArkModContext* ctx);
int ark_test_cpp_p3_graphics_post(const ArkHostAPI* host, const ArkModContext* ctx);
int ark_test_cpp_p4_audio_fft(const ArkHostAPI* host, const ArkModContext* ctx);
}

#include "../extensions/scenecontrol/compiler/sc_lua_compiler.hpp"
#include "../extensions/scenecontrol/core/sc_graph.hpp"
#include "../extensions/scenecontrol/runtime/sc_blend_modes.hpp"
#include "../extensions/scenecontrol/runtime/sc_fft_adapter.hpp"
#include "../extensions/scenecontrol/runtime/sc_layer_runtime.hpp"
#include "../extensions/scenecontrol/runtime/sc_legacy_specialscene.hpp"
#include "../extensions/scenecontrol/runtime/sc_notegroup_adapter.hpp"
#include "../extensions/scenecontrol/runtime/sc_post_adapter.hpp"

namespace ark::tests {

void sc_test_begin_alloc_counting() noexcept;
uint64_t sc_test_end_alloc_counting() noexcept;

namespace {

constexpr float kEps = 1e-3f;

bool near_f(float a, float b, float eps = kEps) noexcept {
    return std::fabs(a - b) <= eps;
}

class P4TestOnlineSyncIsolator final : public runtime::OnlineSyncIsolator {
public:
    bool hooks_ready = true;

    runtime::IsolationRuntimeStatus runtime_status() const override {
        auto st = OnlineSyncIsolator::runtime_status();
        if (hooks_ready) {
            st.result_builders_hooked = 5;
            st.online_eligible_hooked = true;
            st.normal_submit_hooked = true;
            st.result_submits_hooked = 7;
            st.http_send_guard_hooked = true;
            st.cloud_scores_hooked = true;
            st.cloud_clears_hooked = true;
            st.score_manager_save_score_hooked = true;
            st.score_manager_save_clear_hooked = true;
        }
        return st;
    }
};

struct P4DummyModCtx {
    uint64_t magic = 0x53435034ULL;
};

struct P4MockFmodFftParam {
    int length = 1024;
    int numchannels = 1;
    float* spectrum[32]{};
};

struct P4MockFmodEnv {
    static inline P4MockFmodEnv* s_cur = nullptr;
    int fake_system = 1;
    int fake_channel = 2;
    int fake_dsp_seq = 100;
    std::unordered_set<void*> live_dsps;
    std::array<float, 1024> bins{};
    P4MockFmodFftParam param{};
    int last_window_size = 0;
    int last_window_type = 0;
    int last_dsp_type = -1;

    P4MockFmodEnv() {
        param.length = 1024;
        param.numchannels = 1;
        param.spectrum[0] = bins.data();
    }

    runtime::FmodApiTable make_table() {
        s_cur = this;
        runtime::FmodApiTable t{};
        t.channel_set_frequency = [](void*, float) -> int { return 0; };
        t.channel_get_frequency = [](void*, float* hz) -> int {
            if (hz) *hz = 44100.0f;
            return 0;
        };
        t.channel_set_position = [](void*, uint32_t, uint32_t) -> int { return 0; };
        t.channel_get_position = [](void*, uint32_t* pos, uint32_t) -> int {
            if (pos) *pos = 0;
            return 0;
        };
        t.channel_set_paused = [](void*, int) -> int { return 0; };
        t.channel_get_paused = [](void*, int* p) -> int {
            if (p) *p = 0;
            return 0;
        };
        t.channel_get_system_object = [](void*, void** sys) -> int {
            if (!s_cur || !sys) return 1;
            *sys = &s_cur->fake_system;
            return 0;
        };
        t.system_create_dsp_by_type = [](void*, int type, void** dsp) -> int {
            if (!s_cur || !dsp) return 1;
            s_cur->last_dsp_type = type;
            void* ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(s_cur->fake_dsp_seq++));
            s_cur->live_dsps.insert(ptr);
            *dsp = ptr;
            return 0;
        };
        t.dsp_set_parameter_int = [](void*, int index, int value) -> int {
            if (!s_cur) return 1;
            if (index == 0) s_cur->last_window_size = value;
            if (index == 1) s_cur->last_window_type = value;
            return 0;
        };
        t.dsp_get_parameter_data = [](void*, int, void** data, uint32_t* len, char*, int) -> int {
            if (!s_cur || !data || !len) return 1;
            *data = &s_cur->param;
            *len = static_cast<uint32_t>(sizeof(s_cur->param));
            return 0;
        };
        t.channel_add_dsp = [](void*, int, void*) -> int { return 0; };
        t.channel_remove_dsp = [](void*, void*) -> int { return 0; };
        t.dsp_release = [](void* dsp) -> int {
            if (!s_cur) return 1;
            s_cur->live_dsps.erase(dsp);
            return 0;
        };
        return t;
    }
};

struct P4AudioHarness {
    runtime::FmodAudioService audio;
    core::ModBus bus;
    core::OwnerToken owner;
    std::unique_ptr<runtime::AudioCAbiBridge> bridge;
    const ArkAudioAPI* api = nullptr;

    explicit P4AudioHarness(runtime::ISandboxIsolationPort* iso, std::string_view mod_id = "ark.scenecontrol") {
        audio.bind_isolation(iso);
        core::ModManifest mf{};
        mf.id = std::string(mod_id);
        mf.capabilities = ARK_CAP_AUDIO_CONTROL;
        owner = core::issue_owner(mf, core::Backend::Native);

        runtime::AudioCAbiBridgeConfig cfg{};
        cfg.audio = &audio;
        cfg.isolation = iso;
        cfg.authenticate_context = [tok = owner](const ArkModContext* ctx) -> core::OwnerToken {
            return ctx ? tok : core::OwnerToken{};
        };
        bridge = std::make_unique<runtime::AudioCAbiBridge>(std::move(cfg));
        bridge->export_to_mod_bus(bus);
        ArkModApiExport exp{};
        if (bus.import_native_api(ARK_AUDIO_API_MOD_ID, ARK_AUDIO_API_NAME, ARK_AUDIO_API_VERSION, &exp)) {
            api = static_cast<const ArkAudioAPI*>(exp.api_table);
        }
    }

    ~P4AudioHarness() {
        if (bridge) bridge->unexport();
    }
};

struct P4UiApiHarness {
    static inline runtime::CocosBridge* s_bridge = nullptr;
    ArkUiTreeAPI table{};

    explicit P4UiApiHarness(runtime::CocosBridge* bridge) {
        s_bridge = bridge;
        table.api_version = ARK_UI_TREE_API_VERSION;
        table.struct_size = static_cast<uint32_t>(sizeof(ArkUiTreeAPI));
        table.set_handle_position = [](uint64_t h, float x, float y) -> bool {
            return s_bridge && s_bridge->set_position(h, x, y);
        };
        table.set_handle_scale = [](uint64_t h, float sx, float sy) -> bool {
            return s_bridge && s_bridge->set_scale(h, sx, sy);
        };
        table.set_handle_rotation = [](uint64_t h, float deg) -> bool {
            return s_bridge && s_bridge->set_rotation(h, deg);
        };
        table.set_handle_anchor = [](uint64_t h, float ax, float ay) -> bool {
            return s_bridge && s_bridge->set_anchor(h, ax, ay);
        };
        table.set_handle_opacity = [](uint64_t h, uint8_t op) -> bool {
            return s_bridge && s_bridge->set_opacity(h, op);
        };
        table.set_handle_visible = [](uint64_t h, bool vis) -> bool {
            return s_bridge && s_bridge->set_visible(h, vis);
        };
        table.size_handle_sprite = [](uint64_t h, float w, float h_val) -> bool {
            return s_bridge && s_bridge->set_content_size(h, w, h_val);
        };
        table.set_handle_transform_3d = [](uint64_t h, uint32_t kind, float x, float y, float z) -> bool {
            return s_bridge && kind <= 2u &&
                   s_bridge->set_transform_3d(h, static_cast<ArkNodeTransform3D>(kind), ArkVec3{x, y, z});
        };
    }

    ~P4UiApiHarness() { s_bridge = nullptr; }
};

// Complete deterministic mock GLES 2.0/3.0 state machine for verifying post-process,
// GrabPass, glBlendEquation apply/restore, capability probing, and 0-leak teardown.
struct MockGlesState {
    std::string version = "OpenGL ES 3.0 Mock";
    std::string extensions = "GL_EXT_blend_minmax";

    int32_t viewport[4]{16, 8, 1280, 720};
    int32_t bound_fbo = 7;
    int32_t read_fbo = 17;
    int32_t depth_bits = 24;
    unsigned depth_blits = 0;
    int32_t current_prog = 99;
    int32_t active_tex = 0x84C0; // GL_TEXTURE0
    int32_t bound_tex[4]{11, 22, 0, 0};
    int32_t bound_vbo = 33;
    uint8_t color_mask[4]{1, 1, 1, 0};
    bool cap_blend = true;
    bool cap_scissor = true;
    bool cap_depth = true;
    bool cap_cull = true;
    struct Attrib {
        int32_t buffer = 71, size = 3, type = 0x1406, normalized = 0, stride = 24;
        const void* pointer = reinterpret_cast<const void*>(12);
    };
    std::array<Attrib, 8> attribs{};
    std::array<int32_t, 8> attrib_enabled{1, 0, 1, 0, 0, 0, 0, 0};
    uint32_t blend_equation = 0x8006u; // GL_FUNC_ADD

    uint32_t next_id = 100u;
    std::unordered_set<uint32_t> live_shaders;
    std::unordered_set<uint32_t> live_programs;
    std::unordered_set<uint32_t> live_vbos;
    std::unordered_set<uint32_t> live_fbos;
    std::unordered_set<uint32_t> live_textures;

    uint64_t copy_tex_calls = 0;
    uint64_t draw_arrays_calls = 0;
    std::vector<uint32_t> blend_eq_history;
    int32_t last_effects_uniform = -1;

    static inline MockGlesState* s_cur = nullptr;

    static void gl_get_integerv(uint32_t pname, int32_t* data) {
        auto* s = s_cur;
        if (!s || !data) return;
        switch (pname) {
            case 0x0BA2u: std::memcpy(data, s->viewport, sizeof(s->viewport)); break;
            case 0x8CA6u: *data = s->bound_fbo; break;
            case 0x8CAAu: *data = s->read_fbo; break;
            case 0x0D56u: *data = s->depth_bits; break;
            case 0x0D57u: *data = 8; break;
            case 0x8B8Du: *data = s->current_prog; break;
            case 0x84E0u: *data = s->active_tex; break;
            case 0x8069u: {
                const int idx = std::clamp(s->active_tex - 0x84C0, 0, 3);
                *data = s->bound_tex[idx];
                break;
            }
            case 0x8894u: *data = s->bound_vbo; break;
            case 0x8009u: *data = static_cast<int32_t>(s->blend_equation); break;
            default: *data = 0; break;
        }
    }
    static void gl_get_booleanv(uint32_t pname, uint8_t* data) {
        auto* s = s_cur;
        if (!s || !data) return;
        if (pname == 0x0C23u) std::memcpy(data, s->color_mask, 4);
    }
    static void gl_get_vertex_attribiv(uint32_t idx, uint32_t pname, int32_t* params) {
        auto* s = s_cur;
        if (!s || !params) return;
        if (idx >= s->attribs.size()) return;
        const auto& a = s->attribs[idx];
        switch (pname) {
            case 0x8622u: *params = s->attrib_enabled[idx]; break;
            case 0x889fu: *params = a.buffer; break;
            case 0x8623u: *params = a.size; break;
            case 0x8624u: *params = a.stride; break;
            case 0x8625u: *params = a.type; break;
            case 0x886au: *params = a.normalized; break;
        }
    }
    static void gl_get_vertex_attrib_pointer(uint32_t idx, uint32_t pname, void** out) {
        if (s_cur && out && idx < s_cur->attribs.size() && pname == 0x8645u)
            *out = const_cast<void*>(s_cur->attribs[idx].pointer);
    }
    static uint8_t gl_is_enabled(uint32_t cap) {
        auto* s = s_cur;
        if (!s) return 0;
        switch (cap) {
            case 0x0BE2u: return s->cap_blend ? 1u : 0u;
            case 0x0C11u: return s->cap_scissor ? 1u : 0u;
            case 0x0B71u: return s->cap_depth ? 1u : 0u;
            case 0x0B44u: return s->cap_cull ? 1u : 0u;
            default: return 0u;
        }
    }
    static void gl_enable(uint32_t cap) {
        auto* s = s_cur;
        if (!s) return;
        if (cap == 0x0BE2u) s->cap_blend = true;
        else if (cap == 0x0C11u) s->cap_scissor = true;
        else if (cap == 0x0B71u) s->cap_depth = true;
        else if (cap == 0x0B44u) s->cap_cull = true;
    }
    static void gl_disable(uint32_t cap) {
        auto* s = s_cur;
        if (!s) return;
        if (cap == 0x0BE2u) s->cap_blend = false;
        else if (cap == 0x0C11u) s->cap_scissor = false;
        else if (cap == 0x0B71u) s->cap_depth = false;
        else if (cap == 0x0B44u) s->cap_cull = false;
    }
    static void gl_color_mask(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        if (!s_cur) return;
        s_cur->color_mask[0] = r; s_cur->color_mask[1] = g;
        s_cur->color_mask[2] = b; s_cur->color_mask[3] = a;
    }
    static void gl_viewport(int32_t x, int32_t y, int32_t w, int32_t h) {
        if (!s_cur) return;
        s_cur->viewport[0] = x; s_cur->viewport[1] = y;
        s_cur->viewport[2] = w; s_cur->viewport[3] = h;
    }
    static uint32_t gl_create_shader(uint32_t) {
        if (!s_cur) return 0;
        const uint32_t id = s_cur->next_id++;
        s_cur->live_shaders.insert(id);
        return id;
    }
    static void gl_shader_source(uint32_t, int32_t, const char* const*, const int32_t*) {}
    static void gl_compile_shader(uint32_t) {}
    static void gl_get_shaderiv(uint32_t, uint32_t, int32_t* p) { if (p) *p = 1; }
    static void gl_delete_shader(uint32_t id) { if (s_cur) s_cur->live_shaders.erase(id); }
    static uint32_t gl_create_program() {
        if (!s_cur) return 0;
        const uint32_t id = s_cur->next_id++;
        s_cur->live_programs.insert(id);
        return id;
    }
    static void gl_attach_shader(uint32_t, uint32_t) {}
    static void gl_link_program(uint32_t) {}
    static void gl_get_programiv(uint32_t, uint32_t, int32_t* p) { if (p) *p = 1; }
    static void gl_delete_program(uint32_t id) { if (s_cur) s_cur->live_programs.erase(id); }
    static void gl_use_program(uint32_t id) { if (s_cur) s_cur->current_prog = static_cast<int32_t>(id); }
    static int32_t gl_get_uniform_loc(uint32_t, const char* name) {
        if (name && std::strcmp(name, "u_effects") == 0) return 42;
        return 1;
    }
    static int32_t gl_get_attrib_loc(uint32_t, const char* name) {
        if (name && std::strcmp(name, "a_texCoord") == 0) return 1;
        return 0;
    }
    static void gl_uniform1i(int32_t loc, int32_t v) {
        if (s_cur && loc == 42) s_cur->last_effects_uniform = v;
    }
    static void gl_uniform1f(int32_t, float) {}
    static void gl_uniform2f(int32_t, float, float) {}
    static void gl_uniform4fv(int32_t, int32_t, const float*) {}
    static void gl_gen_buffers(int32_t n, uint32_t* b) {
        if (!s_cur || !b) return;
        for (int32_t i = 0; i < n; ++i) { b[i] = s_cur->next_id++; s_cur->live_vbos.insert(b[i]); }
    }
    static void gl_delete_buffers(int32_t n, const uint32_t* b) {
        if (!s_cur || !b) return;
        for (int32_t i = 0; i < n; ++i) s_cur->live_vbos.erase(b[i]);
    }
    static void gl_bind_buffer(uint32_t, uint32_t id) { if (s_cur) s_cur->bound_vbo = static_cast<int32_t>(id); }
    static void gl_buffer_data(uint32_t, ptrdiff_t, const void*, uint32_t) {}
    static void gl_enable_vaa(uint32_t idx) { if (s_cur && idx < s_cur->attrib_enabled.size()) s_cur->attrib_enabled[idx] = 1; }
    static void gl_disable_vaa(uint32_t idx) { if (s_cur && idx < s_cur->attrib_enabled.size()) s_cur->attrib_enabled[idx] = 0; }
    static void gl_va_ptr(uint32_t idx, int32_t size, uint32_t type, uint8_t normalized, int32_t stride, const void* ptr) {
        if (s_cur && idx < s_cur->attribs.size())
            s_cur->attribs[idx] = {s_cur->bound_vbo, size, static_cast<int32_t>(type), normalized, stride, ptr};
    }
    static void gl_gen_textures(int32_t n, uint32_t* t) {
        if (!s_cur || !t) return;
        for (int32_t i = 0; i < n; ++i) { t[i] = s_cur->next_id++; s_cur->live_textures.insert(t[i]); }
    }
    static void gl_delete_textures(int32_t n, const uint32_t* t) {
        if (!s_cur || !t) return;
        for (int32_t i = 0; i < n; ++i) s_cur->live_textures.erase(t[i]);
    }
    static void gl_active_tex(uint32_t unit) { if (s_cur) s_cur->active_tex = static_cast<int32_t>(unit); }
    static void gl_bind_tex(uint32_t, uint32_t id) {
        if (!s_cur) return;
        const int idx = std::clamp(s_cur->active_tex - 0x84C0, 0, 3);
        s_cur->bound_tex[idx] = static_cast<int32_t>(id);
    }
    static void gl_tex_parami(uint32_t, uint32_t, int32_t) {}
    static void gl_tex_image_2d(uint32_t, int32_t, int32_t, int32_t, int32_t, int32_t, uint32_t, uint32_t, const void*) {}
    static void gl_copy_tex_sub(uint32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t) {
        if (s_cur) ++s_cur->copy_tex_calls;
    }
    static void gl_gen_fbs(int32_t n, uint32_t* f) {
        if (!s_cur || !f) return;
        for (int32_t i = 0; i < n; ++i) { f[i] = s_cur->next_id++; s_cur->live_fbos.insert(f[i]); }
    }
    static void gl_delete_fbs(int32_t n, const uint32_t* f) {
        if (!s_cur || !f) return;
        for (int32_t i = 0; i < n; ++i) s_cur->live_fbos.erase(f[i]);
    }
    static void gl_bind_fb(uint32_t target, uint32_t id) {
        if (!s_cur) return;
        if (target != 0x8CA8u) s_cur->bound_fbo = static_cast<int32_t>(id);
        if (target != 0x8CA9u) s_cur->read_fbo = static_cast<int32_t>(id);
    }
    static void gl_blit_fb(int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t, int32_t,
                           uint32_t mask, uint32_t filter) {
        if (s_cur && s_cur->read_fbo == 7 && s_cur->bound_fbo != 7 && mask == 0x0100u && filter == 0x2600u)
            ++s_cur->depth_blits;
    }
    static void gl_fb_tex_2d(uint32_t, uint32_t, uint32_t, uint32_t, int32_t) {}
    uint32_t fail_fb_check = 0;
    static uint32_t gl_check_fb(uint32_t) {
        if (s_cur && s_cur->fail_fb_check && --s_cur->fail_fb_check == 0) return 0x8CD6u;
        return 0x8CD5u;
    }
    static void gl_draw_arrays(uint32_t, int32_t, int32_t) { if (s_cur) ++s_cur->draw_arrays_calls; }
    static const unsigned char* gl_get_string(uint32_t name) {
        if (!s_cur) return nullptr;
        if (name == 0x1F02u) return reinterpret_cast<const unsigned char*>(s_cur->version.c_str());
        if (name == 0x1F03u) return reinterpret_cast<const unsigned char*>(s_cur->extensions.c_str());
        return nullptr;
    }
    static void gl_blend_eq(uint32_t eq) {
        if (!s_cur) return;
        s_cur->blend_equation = eq;
        s_cur->blend_eq_history.push_back(eq);
    }

    static void* proc_loader(const char* name) {
        if (!name) return nullptr;
        const std::string_view sv(name);
        if (sv == "glGetIntegerv") return reinterpret_cast<void*>(&gl_get_integerv);
        if (sv == "glGetBooleanv") return reinterpret_cast<void*>(&gl_get_booleanv);
        if (sv == "glGetVertexAttribPointerv") return reinterpret_cast<void*>(&gl_get_vertex_attrib_pointer);
        if (sv == "glGetVertexAttribiv") return reinterpret_cast<void*>(&gl_get_vertex_attribiv);
        if (sv == "glIsEnabled") return reinterpret_cast<void*>(&gl_is_enabled);
        if (sv == "glEnable") return reinterpret_cast<void*>(&gl_enable);
        if (sv == "glDisable") return reinterpret_cast<void*>(&gl_disable);
        if (sv == "glColorMask") return reinterpret_cast<void*>(&gl_color_mask);
        if (sv == "glViewport") return reinterpret_cast<void*>(&gl_viewport);
        if (sv == "glCreateShader") return reinterpret_cast<void*>(&gl_create_shader);
        if (sv == "glShaderSource") return reinterpret_cast<void*>(&gl_shader_source);
        if (sv == "glCompileShader") return reinterpret_cast<void*>(&gl_compile_shader);
        if (sv == "glGetShaderiv") return reinterpret_cast<void*>(&gl_get_shaderiv);
        if (sv == "glDeleteShader") return reinterpret_cast<void*>(&gl_delete_shader);
        if (sv == "glCreateProgram") return reinterpret_cast<void*>(&gl_create_program);
        if (sv == "glAttachShader") return reinterpret_cast<void*>(&gl_attach_shader);
        if (sv == "glLinkProgram") return reinterpret_cast<void*>(&gl_link_program);
        if (sv == "glGetProgramiv") return reinterpret_cast<void*>(&gl_get_programiv);
        if (sv == "glDeleteProgram") return reinterpret_cast<void*>(&gl_delete_program);
        if (sv == "glUseProgram") return reinterpret_cast<void*>(&gl_use_program);
        if (sv == "glGetUniformLocation") return reinterpret_cast<void*>(&gl_get_uniform_loc);
        if (sv == "glGetAttribLocation") return reinterpret_cast<void*>(&gl_get_attrib_loc);
        if (sv == "glUniform1i") return reinterpret_cast<void*>(&gl_uniform1i);
        if (sv == "glUniform1f") return reinterpret_cast<void*>(&gl_uniform1f);
        if (sv == "glUniform2f") return reinterpret_cast<void*>(&gl_uniform2f);
        if (sv == "glUniform4fv") return reinterpret_cast<void*>(&gl_uniform4fv);
        if (sv == "glGenBuffers") return reinterpret_cast<void*>(&gl_gen_buffers);
        if (sv == "glDeleteBuffers") return reinterpret_cast<void*>(&gl_delete_buffers);
        if (sv == "glBindBuffer") return reinterpret_cast<void*>(&gl_bind_buffer);
        if (sv == "glBufferData") return reinterpret_cast<void*>(&gl_buffer_data);
        if (sv == "glEnableVertexAttribArray") return reinterpret_cast<void*>(&gl_enable_vaa);
        if (sv == "glDisableVertexAttribArray") return reinterpret_cast<void*>(&gl_disable_vaa);
        if (sv == "glVertexAttribPointer") return reinterpret_cast<void*>(&gl_va_ptr);
        if (sv == "glGenTextures") return reinterpret_cast<void*>(&gl_gen_textures);
        if (sv == "glDeleteTextures") return reinterpret_cast<void*>(&gl_delete_textures);
        if (sv == "glActiveTexture") return reinterpret_cast<void*>(&gl_active_tex);
        if (sv == "glBindTexture") return reinterpret_cast<void*>(&gl_bind_tex);
        if (sv == "glTexParameteri") return reinterpret_cast<void*>(&gl_tex_parami);
        if (sv == "glTexImage2D") return reinterpret_cast<void*>(&gl_tex_image_2d);
        if (sv == "glCopyTexSubImage2D") return reinterpret_cast<void*>(&gl_copy_tex_sub);
        if (sv == "glGenFramebuffers") return reinterpret_cast<void*>(&gl_gen_fbs);
        if (sv == "glDeleteFramebuffers") return reinterpret_cast<void*>(&gl_delete_fbs);
        if (sv == "glBlitFramebuffer") return reinterpret_cast<void*>(&gl_blit_fb);
        if (sv == "glBindFramebuffer") return reinterpret_cast<void*>(&gl_bind_fb);
        if (sv == "glFramebufferTexture2D") return reinterpret_cast<void*>(&gl_fb_tex_2d);
        if (sv == "glCheckFramebufferStatus") return reinterpret_cast<void*>(&gl_check_fb);
        if (sv == "glDrawArrays") return reinterpret_cast<void*>(&gl_draw_arrays);
        if (sv == "glGetString") return reinterpret_cast<void*>(&gl_get_string);
        if (sv == "glBlendEquation") return reinterpret_cast<void*>(&gl_blend_eq);
        return nullptr;
    }
};

struct P4SyntheticNodeBuf {
    alignas(16) std::array<uint8_t, 0x400> bytes{};
    void* ptr() noexcept { return bytes.data(); }
    void init_default(const bindings::ResolvedBindings& b) noexcept {
        bytes.fill(0);
        const bindings::CocosNodeView nv(ptr(), b);
        nv.set_visible_field(true);
        nv.set_displayed_color_field({255, 255, 255});
        nv.set_displayed_opacity_field(255);
    }
};

struct P4SyntheticLogicNoteBuf {
    alignas(16) std::array<uint8_t, 0x200> bytes{};
    void* ptr() noexcept { return bytes.data(); }
};

void identity_mat16(float out[16]) noexcept {
    std::memset(out, 0, 16 * sizeof(float));
    out[0] = out[5] = out[10] = out[15] = 1.0f;
}

} // namespace

// -----------------------------------------------------------------------------
// P4-1: 7+2 PostProcess evaluation, honest supported_mask, 0-cost bypass,
//       hudZ-1 flush, 6-level Bloom pyramid, GLES 2.0 state save/restore,
//       EVENT_RENDERER_RECREATED self-healing & 0-leak release
// -----------------------------------------------------------------------------
void test_p4_post_lua_controllers() {
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;
    files::ScopedTempDir dir("sc_post_lua");
    files::write_text_file(dir / "init.lua", R"(
        local p = PostProcessing
        local blur = p.motionBlur
        blur.enableEffect({"shutterAngle", "sampleCount"})
        p.motionBlur.shutterAngle = Channel.constant(135)
        blur.sampleCount = Channel.constant(12.75)
        local dof = p.depthOfField
        dof:enableEffect({"focusDistance", "focalLength"})
        dof.focusDistance = Channel.constant(6)
        dof.focalLength = Channel.constant(80)
        p.bloom.enableEffect({"intensity"})
        p.bloom.intensity = Channel.constant(2)
        p.vignette.enableEffect({"intensity"})
        p.vignette.intensity = Channel.constant(0.5)
        p.lensDistortion.enableEffect({"intensity"})
        p.lensDistortion.intensity = Channel.constant(10)
        p.grain.enableEffect({"intensity"})
        p.grain.intensity = Channel.constant(0.25)
        p.autoExposure.enableEffect({"keyValue"})
        p.chromaticAberration.enableEffect({"intensity"})
        p.chromaticAberration.intensity = Channel.constant(0.25)
        p.chromaticAberration.setFastMode(true)
        p.colorGrading.enableEffect({"contrast"})
        p.colorGrading.contrast = Channel.constant(24)
    )");
    ScLuaCompileOptions opts{};
    opts.scenecontrol_dir = dir.path().string();
    auto result = ScenecontrolLuaCompiler::compile(opts);
    ARK_CHECK(result.ok);
    ScContext frame{};
    ARK_CHECK(result.graph.sample(frame));
    ScPostProcessAdapter adapter;
    ARK_CHECK(adapter.bind_graph(&result.graph));
    ARK_CHECK(adapter.diagnostics().empty() && adapter.requested_mask() == 0x1ffu);
    ARK_CHECK(adapter.evaluate_only(&result.graph, true, 0x1ffu));
    const auto& st = adapter.cached_state();
    ARK_CHECK(st.active_mask == 0x1ffu);
    ARK_CHECK(st.motion_blur[0] == 135 && st.motion_blur[1] == 12);
    ARK_CHECK(st.dof[0] == 6 && st.dof[1] == 5.6f && st.dof[2] == 80);
    ARK_CHECK(st.flags & ARK_POST_STATE_FLAG_CHROMA_FAST);
}

void test_p4_1_post_process_7_plus_2_gl_state_bypass_and_recreate() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    // 0. Zero-intensity bypass graph (all 5 intensity-gated effects = 0 at t=100ms, active at t=600ms)
    const std::string bypass_json = R"([
      {"Type":"versioning","Properties":[0]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.key","Properties":["0,0,inconst","500,1,inconst"]},
      {"Type":"channel.const","Properties":[0.5]},
      {"Type":"channel.const","Properties":[2.0]},
      {"Type":"channel.const","Properties":[6.0]},
      {"Type":"channel.const","Properties":[255]},
      {"Type":"channel.const","Properties":[0.25]},
      {"Type":"channel.const","Properties":[0.8]},
      {"Type":"channel.const","Properties":[0.0]},
      {"Type":"bloom","Properties":[true,true,false,false,false,false,false,false,2,4,3,3,5,1,6,6,6,6,9,9,9,false]},
      {"Type":"vignette","Properties":[true,false,false,true,false,false,9,9,9,9,9,9,9,3,3,2,3,1,false]},
      {"Type":"chromaticAberration","Properties":[true,true,2,false]},
      {"Type":"lensDistortion","Properties":[true,true,false,false,false,false,false,2,1,1,9,9,1]},
      {"Type":"grain","Properties":[true,true,false,false,2,1,8]}
    ])";

    // Full 7+2 graph containing all 7 core PostProcess controllers + 2 unsupported (DepthOfField, MotionBlur)
    const std::string json = R"([
      {"Type":"versioning","Properties":[0]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.key","Properties":["0,0,inconst","500,1,inconst"]},
      {"Type":"channel.const","Properties":[0.5]},
      {"Type":"channel.const","Properties":[2.0]},
      {"Type":"channel.const","Properties":[6.0]},
      {"Type":"channel.const","Properties":[255]},
      {"Type":"channel.const","Properties":[0.25]},
      {"Type":"channel.const","Properties":[0.8]},
      {"Type":"channel.const","Properties":[0.0]},
      {"Type":"bloom","Properties":[true,true,false,false,false,false,false,false,2,4,3,3,5,1,6,6,6,6,9,9,9,false]},
      {"Type":"vignette","Properties":[true,false,false,true,false,false,9,9,9,9,9,9,9,3,3,2,3,1,false]},
      {"Type":"chromaticAberration","Properties":[true,true,2,false]},
      {"Type":"colorGrading","Properties":[true,true,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,false,5,9,6,6,6,6,9,9,9,9,1,9,9,9,1,9,9,9,1,1,1,1,9,1,1,1,9,1,1,1,9]},
      {"Type":"lensDistortion","Properties":[true,true,false,false,false,false,false,2,1,1,9,9,1]},
      {"Type":"grain","Properties":[true,true,false,false,2,1,8]},
      {"Type":"autoExposure","Properties":[true,false,true,true,true,false,false,9,9,9,1,4,1,1,1]},
      {"Type":"depthOfField","Properties":[true,true,true,true,5,4,5]},
      {"Type":"motionBlur","Properties":[true,true,true,5,4]}
    ])";

    ScGraph g_bypass, g;
    std::string err;
    ARK_CHECK(ScGraph::parse_sc_json(bypass_json, &g_bypass, &err));
    ARK_CHECK(ScGraph::parse_sc_json(json, &g, &err));

    auto ops_owned = std::make_unique<MockNodeOps>();
    auto* ops = ops_owned.get();
    CocosBridge bridge(std::move(ops_owned));

    P4TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 41;
    isolator.begin_gameplay_session("test_p4_1", &fake_scene);
    isolator.bind_result_run(&fake_scene, 410u, 41u, 2, 1u);

    MockNode* scene_node = ops->alloc_node("GameScene");
    MockNode* hud_node = ops->alloc_node("HUD");
    hud_node->z_order = 100;
    const ArkNodeHandle scene_h = bridge.wrap_borrowed_node(scene_node, &fake_scene);
    const ArkNodeHandle hud_h = bridge.wrap_borrowed_node(hud_node, &fake_scene);

    GameplayVisualsServiceConfig vcfg{};
    vcfg.isolator = &isolator;
    vcfg.cocos_bridge = &bridge;
    GameplayVisualsService visuals(vcfg);
    GameplayVisualsService::MockCameraBinding mock{};
    mock.scene = &fake_scene;
    mock.run_id = 410u;
    visuals.set_mock_camera_binding_for_test(mock);
    visuals.set_mock_native_targets_for_test({
        {ARK_VISUAL_TARGET_SCENE, scene_h},
        {ARK_VISUAL_TARGET_HUD, hud_h},
    });

    MockGlesState gl_state{};
    MockGlesState::s_cur = &gl_state;

    GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, nullptr);
    post.set_gl_proc_loader(&MockGlesState::proc_loader);
    uint64_t flush_calls = 0;
    post.set_renderer_flush_hook_for_test([&](void*) { ++flush_calls; });

    P4DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    auto post_api = post.api_table();
    // Simulate an older host which only provides the seven built-in filters.
    post_api.post_attach_with_filters = nullptr;
    ScPostProcessAdapter adapter;
    adapter.bind_host_apis(ctx, &visuals.api_table(), &post_api);
    ARK_CHECK(adapter.bind_graph(&g));
    ARK_CHECK(adapter.has_work());
    ARK_CHECK(adapter.attach_to_scene());

    // Honest supported_mask: strictly the 7 core effects; DepthOfField & MotionBlur MUST be 0 & reported!
    ARK_CHECK(adapter.supported_mask() == ARK_POST_EFFECT_CORE_7);
    const uint32_t unsupported = adapter.requested_mask() & ~adapter.supported_mask();
    ARK_CHECK((unsupported & ARK_POST_EFFECT_DEPTH_OF_FIELD) != 0u);
    ARK_CHECK((unsupported & ARK_POST_EFFECT_MOTION_BLUR) != 0u);
    ARK_CHECK(adapter.diagnostics().size() >= 2u);

    const uint64_t pass_id = adapter.pass_id();
    ARK_CHECK(pass_id != 0u);
    auto insp0 = post.inspect_post_pass(pass_id);
    ARK_CHECK(insp0.has_value());
    ARK_CHECK(insp0->z_order == 99); // hudZ (100) - 1!

    // 1. All intensity-gated effects disabled (t = 100ms on bypass_json): first-line bypass -> 0 flushes, 0 GL calls!
    ScContext sc_ctx{};
    {
        ScPostProcessAdapter bypass_adapter;
        bypass_adapter.bind_host_apis(ctx, &visuals.api_table(), &post.api_table());
        ARK_CHECK(bypass_adapter.bind_graph(&g_bypass));
        ARK_CHECK(bypass_adapter.attach_to_scene());
        const uint64_t bp_id = bypass_adapter.pass_id();
        sc_ctx.timing = 100.0;
        ARK_CHECK(g_bypass.sample(sc_ctx));
        ARK_CHECK(bypass_adapter.update_frame(&g_bypass, true));
        ARK_CHECK(bypass_adapter.active_mask() == 0u);
        ARK_CHECK(!post.execute_post_pass(bp_id, nullptr));
        ARK_CHECK(flush_calls == 0u);
        ARK_CHECK(gl_state.copy_tex_calls == 0u);
        ARK_CHECK(gl_state.draw_arrays_calls == 0u);
        ARK_CHECK(post.inspect_post_pass(bp_id)->bypass_count == 1u);
        bypass_adapter.teardown();
    }

    // 2. Enable all 7 core effects (t = 600ms): flush + 6-level Bloom pyramid + composite + GL state invariance!
    sc_ctx.timing = 600.0;
    ARK_CHECK(g.sample(sc_ctx));
    // A failed upload must retry even if all sampled channels remain constant.
    post_api.post_update = +[](const ArkModContext*, uint64_t, const ArkPostProcessState*, bool) {
        return ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    ARK_CHECK(!adapter.update_frame(&g, true));
    post_api.post_update = post.api_table().post_update;
    ARK_CHECK(adapter.update_frame(&g, false));
    ARK_CHECK(post.execute_post_pass(pass_id, nullptr));
    ARK_CHECK(flush_calls == 1u);
    ARK_CHECK(gl_state.copy_tex_calls == 1u);
    ARK_CHECK(gl_state.draw_arrays_calls >= 2u); // Bloom pyramid + final composite
    ARK_CHECK(gl_state.last_effects_uniform == static_cast<int32_t>(ARK_POST_EFFECT_CORE_7));

    auto insp1 = post.inspect_post_pass(pass_id);
    ARK_CHECK(insp1->draw_count == 1u);
    ARK_CHECK(insp1->bloom_levels_last >= 1u && insp1->bloom_levels_last <= 6u);
    ARK_CHECK(insp1->gpu_initialized && !insp1->gpu_context_lost);

    // Verify 100% GLES 2.0 state restoration after post-process pass returns!
    ARK_CHECK(gl_state.viewport[0] == 16 && gl_state.viewport[1] == 8 &&
              gl_state.viewport[2] == 1280 && gl_state.viewport[3] == 720);
    ARK_CHECK(gl_state.bound_fbo == 7 && gl_state.read_fbo == 17);
    ARK_CHECK(gl_state.current_prog == 99);
    ARK_CHECK(gl_state.active_tex == 0x84C0);
    ARK_CHECK(gl_state.bound_tex[0] == 11 && gl_state.bound_tex[1] == 22);
    ARK_CHECK(gl_state.bound_vbo == 33);
    for (const auto& attr : gl_state.attribs) {
        ARK_CHECK(attr.buffer == 71 && attr.size == 3 && attr.type == 0x1406 && attr.stride == 24);
        ARK_CHECK(attr.pointer == reinterpret_cast<const void*>(12));
    }
    ARK_CHECK(gl_state.color_mask[0] == 1 && gl_state.color_mask[1] == 1 &&
              gl_state.color_mask[2] == 1 && gl_state.color_mask[3] == 0);
    ARK_CHECK(gl_state.cap_blend && gl_state.cap_scissor && gl_state.cap_depth && gl_state.cap_cull);
    ARK_CHECK(gl_state.attrib_enabled[0] == 1 && gl_state.attrib_enabled[1] == 0);

    // Incomplete attachments must preserve the native queue on both halves of Bloom.
    ARK_CHECK(insp1->bloom_levels_last > 1u);
    for (uint32_t fail_at : {1u, static_cast<uint32_t>(insp1->bloom_levels_last + 1u)}) {
        gl_state.fail_fb_check = fail_at;
        ARK_CHECK(!post.execute_post_pass(pass_id, nullptr));
        ARK_CHECK(gl_state.fail_fb_check == 0u);
        ARK_CHECK(gl_state.bound_fbo == 7 && gl_state.bound_vbo == 33 && gl_state.current_prog == 99);
        ARK_CHECK(gl_state.attribs[0].buffer == 71 && gl_state.attribs[1].stride == 24);
        const auto failed = post.inspect_post_pass(pass_id);
        ARK_CHECK(failed->draw_count == 1u && failed->bloom_levels_last == 0u);
        ARK_CHECK(failed->grain_frame_counter == insp1->grain_frame_counter);
    }

    // Deterministic Grain seed reset on discontinuity
    const uint32_t seed_after_first = insp1->grain_frame_counter;
    ARK_CHECK(adapter.update_frame(&g, false));
    ARK_CHECK(post.execute_post_pass(pass_id, nullptr));
    ARK_CHECK(post.inspect_post_pass(pass_id)->grain_frame_counter == seed_after_first + 1u);
    ARK_CHECK(adapter.update_frame(&g, /*discontinuity=*/true));
    ARK_CHECK(post.execute_post_pass(pass_id, nullptr));
    ARK_CHECK(post.inspect_post_pass(pass_id)->grain_frame_counter == seed_after_first);

    // 3. EVENT_RENDERER_RECREATED self-healing (drop stale GL handles -> rebuild cleanly on next active frame)
    gl_state.live_programs.clear();
    gl_state.live_vbos.clear();
    gl_state.live_fbos.clear();
    gl_state.live_textures.clear();
    post.notify_renderer_recreated();
    ARK_CHECK(post.inspect_post_pass(pass_id)->gpu_context_lost);
    ARK_CHECK(!post.inspect_post_pass(pass_id)->gpu_initialized);
    ARK_CHECK(post.inspect_post_pass(pass_id)->recreate_count == 1u);

    ARK_CHECK(post.execute_post_pass(pass_id, nullptr));
    ARK_CHECK(post.inspect_post_pass(pass_id)->gpu_initialized);
    ARK_CHECK(!post.inspect_post_pass(pass_id)->gpu_context_lost);
    ARK_CHECK(!gl_state.live_programs.empty() && !gl_state.live_vbos.empty() &&
              !gl_state.live_fbos.empty() && !gl_state.live_textures.empty());

    // 4. Release & zero-leak GL resource deletion
    adapter.teardown();
    ARK_CHECK(post.active_post_pass_count() == 0u);
    ARK_CHECK(gl_state.live_shaders.empty());
    ARK_CHECK(gl_state.live_programs.empty());
    ARK_CHECK(gl_state.live_vbos.empty());
    ARK_CHECK(gl_state.live_fbos.empty());
    ARK_CHECK(gl_state.live_textures.empty());

    // The extended API adds the client filters, including a history frame.
    post_api = post.api_table();
    ScPostProcessAdapter full;
    full.bind_host_apis(ctx, &visuals.api_table(), &post_api);
    ARK_CHECK(full.bind_graph(&g) && full.attach_to_scene());
    ARK_CHECK(full.supported_mask() == 0x1ffu && full.diagnostics().empty());
    ARK_CHECK(full.update_frame(&g, true));
    ARK_CHECK(full.cached_state().active_mask == 0x1ffu);
    const auto draw = [&]() {
        const auto before = gl_state.draw_arrays_calls;
        if (!post.execute_post_pass(full.pass_id(), nullptr) ||
            gl_state.bound_fbo != 7 || gl_state.read_fbo != 17 || gl_state.current_prog != 99 ||
            gl_state.bound_tex[0] != 11 || gl_state.bound_tex[1] != 22) return uint64_t{0};
        return static_cast<uint64_t>(gl_state.draw_arrays_calls - before);
    };
    const auto first = draw();
    ARK_CHECK(first > 0 && gl_state.depth_blits == 1);
    gl_state.depth_bits = 0;
    ARK_CHECK(draw() == first + 2u && gl_state.depth_blits == 1);
    gl_state.depth_bits = 16;
    ARK_CHECK(gl_state.live_programs.size() == 5u);
    ARK_CHECK(draw() == first + 2u);
    ARK_CHECK(full.update_frame(&g, true));
    ARK_CHECK(draw() == first);
    ARK_CHECK(draw() == first + 2u);
    gl_state.viewport[2] = 1232;
    ARK_CHECK(draw() == first);
    gl_state.live_programs.clear();
    gl_state.live_vbos.clear();
    gl_state.live_fbos.clear();
    gl_state.live_textures.clear();
    post.notify_renderer_recreated();
    ARK_CHECK(draw() == first);
    ARK_CHECK(gl_state.live_programs.size() == 5u);
    full.teardown();
    ARK_CHECK(gl_state.live_programs.empty() && gl_state.live_vbos.empty());
    ARK_CHECK(gl_state.live_fbos.empty() && gl_state.live_textures.empty());

    MockGlesState::s_cur = nullptr;
}

// -----------------------------------------------------------------------------
// P4-2: FMOD_DSP_TYPE_FFT on-demand attach, single-pull frame cache, ArcCreate
//       FFTChannel smoothing/clamping, sub-ms DSP clock & 10x song switch 0-leak
// -----------------------------------------------------------------------------
void test_p4_2_fmod_fft_smoothing_on_demand_dsp_and_10x_switch_zero_leak() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    P4TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 42;
    isolator.begin_gameplay_session("test_p4_2", &fake_scene);
    isolator.bind_result_run(&fake_scene, 420u, 42u, 2, 1u);

    P4MockFmodEnv fmod_env;
    P4AudioHarness audio_h(&isolator);
    auto& audio = audio_h.audio;
    audio.bind_api_table(fmod_env.make_table());
    (void)audio.resolve_channel(&fmod_env.fake_channel);
    ARK_CHECK(audio_h.api != nullptr);

    P4DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    // 1. Graph WITHOUT channel.fft -> ScFftAdapter MUST NOT attach any FMOD FFT DSP!
    const std::string no_fft_json = R"([
      {"Type":"versioning","Properties":[0]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"bg","Properties":[null,1,false,1,1,1,1,1,1,1,1,1,false,1,1,1,1,1,1,1,false,1,1,1,1,1,1,1,1]}
    ])";
    ScGraph g_no_fft;
    std::string err;
    ARK_CHECK(ScGraph::parse_sc_json(no_fft_json, &g_no_fft, &err));

    ScFftAdapter fft;
    fft.bind_host_api(ctx, audio_h.api);
    ARK_CHECK(!fft.bind_graph(&g_no_fft));
    ARK_CHECK(!fft.requires_fft());
    ARK_CHECK(!fft.lease_active());
    ARK_CHECK(audio.fft_dsp_attach_count() == 0u);

    // 2. Graph WITH two channel.fft nodes -> on-demand attach, single-pull per frame, EMA smoothing + clamping!
    // Note: scalar is already pre-scaled as emitted by ArcCreate/Lua compiler; adapter must NOT double-multiply.
    const std::string fft_json = R"([
      {"Type":"versioning","Properties":[0]},
      {"Type":"channel.fft","Properties":[0,3,0.1,0.9,0.5,1.0]},
      {"Type":"channel.fft","Properties":[4,7,0.0,2.0,0.0,0.5]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"bg","Properties":[null,3,true,1,2,3,3,3,3,3,3,3,false,3,3,3,3,3,3,3,false,3,3,3,3,3,3,3,3]}
    ])";
    ScGraph g_fft;
    ARK_CHECK(ScGraph::parse_sc_json(fft_json, &g_fft, &err));
    ARK_CHECK((g_fft.required_context() & SC_CTX_FFT) != 0u);

    ARK_CHECK(fft.bind_graph(&g_fft));
    ARK_CHECK(fft.requires_fft());
    ARK_CHECK(fft.lease_active());
    ARK_CHECK(audio.fft_dsp_attach_count() == 1u);
    ARK_CHECK(audio.fft_dsp_live_count() == 1u);
    ARK_CHECK(fmod_env.last_dsp_type == 26); // FMOD_DSP_TYPE_FFT verified on real Android/iOS binaries!
    ARK_CHECK(fmod_env.last_window_size == 1024);
    ARK_CHECK(fmod_env.last_window_type == 3); // FMOD_DSP_FFT_WINDOW_HANNING

    // Inject deterministic spectrum into mock FMOD DSP data: bins 0..3 = 0.8 (avg = 0.8), bins 4..7 = 0.6 (avg = 0.6)
    fmod_env.bins.fill(0.0f);
    for (size_t i = 0; i <= 3; ++i) fmod_env.bins[i] = 0.8f;
    for (size_t i = 4; i <= 7; ++i) fmod_env.bins[i] = 0.6f;
    audio.set_test_dsp_clock_ms(1234.567);

    // Sub-ms DSP clock check
    double dsp_ms = 0.0;
    ARK_CHECK(fft.query_bgm_dsp_time_ms(&dsp_ms));
    ARK_CHECK(std::fabs(dsp_ms - 1234.567) < 1e-4);

    // Frame 1 (ArcCreate FFTChannel.cs formula: min + (max - min) * smoothed_amp * scalar):
    //   ch1: smooth=0.5 -> amp = 0.5*0 + 0.5*0.8 = 0.4 -> 0.1 + 0.8*0.4 = 0.42 (in [0.1, 0.9])
    //   ch2: smooth=0.0 -> amp = 0.6, scalar=0.5 -> 0.0 + 2.0*(0.6*0.5) = 0.60 (in [0.0, 2.0])
    audio.advance_fft_frame();
    ScContext sc_ctx{};
    sc_ctx.timing = 100.0;
    sc_ctx.userdata = &fft;
    sc_ctx.fft_at = &ScFftAdapter::sc_context_fft_callback;
    ARK_CHECK(g_fft.sample(sc_ctx));
    ARK_CHECK(near_f(g_fft.number_value_or(1), 0.42f, 1e-3f));
    ARK_CHECK(near_f(g_fft.number_value_or(2), 0.60f, 1e-3f));
    // Single-pull frame cache: two FFT channels sampled in one frame -> strictly 1 FMOD pull!
    ARK_CHECK(audio.fft_fmod_pull_count() == 1u);

    // Frame 2 with same spectrum: ch1 approaches 0.8 via EMA -> amp = 0.5*0.4 + 0.5*0.8 = 0.6 -> 0.1 + 0.8*0.6 = 0.58
    audio.advance_fft_frame();
    sc_ctx.timing = 116.0;
    ARK_CHECK(g_fft.sample(sc_ctx));
    ARK_CHECK(near_f(g_fft.number_value_or(1), 0.58f, 1e-3f));
    ARK_CHECK(audio.fft_fmod_pull_count() == 2u);

    // Extreme high bin -> clamped to max=0.9
    fmod_env.bins.fill(10.0f);
    audio.advance_fft_frame();
    sc_ctx.timing = 132.0;
    ARK_CHECK(g_fft.sample(sc_ctx));
    ARK_CHECK(near_f(g_fft.number_value_or(1), 0.9f, 1e-3f));

    // 3. 10 consecutive song-switch / retry / forget_song cycles -> strictly 0 live DSP leaks!
    fft.teardown();
    ARK_CHECK(audio.fft_dsp_live_count() == 0u);
    ARK_CHECK(fmod_env.live_dsps.empty());
    for (int cycle = 0; cycle < 10; ++cycle) {
        (void)audio.resolve_channel(&fmod_env.fake_channel);
        ARK_CHECK(fft.bind_graph(&g_fft));
        ARK_CHECK(audio.fft_dsp_live_count() == 1u);
        audio.advance_fft_frame();
        sc_ctx.timing = 200.0 + static_cast<double>(cycle) * 10.0;
        ARK_CHECK(g_fft.sample(sc_ctx));
        if (cycle % 2 == 0) {
            audio.forget_song(); // Simulate song switch / retry channel teardown
        }
        fft.teardown();
        ARK_CHECK(audio.fft_dsp_live_count() == 0u);
        ARK_CHECK(fmod_env.live_dsps.empty());
    }
    ARK_CHECK(audio.fft_dsp_attach_count() == audio.fft_dsp_detach_count());
    ARK_CHECK(audio.fft_dsp_live_count() == 0u);
    P4MockFmodEnv::s_cur = nullptr;
}

// -----------------------------------------------------------------------------
// P4-3a: VideoBackground source-time sync (play/pause/rate/forward+rewind seek),
//        ScGraph videobg visibility & RGBA/HSV tint, static bg hide/restore,
//        automatic NoteGroup entrance depth-clip with real backend & Anomaly C-ABI
// -----------------------------------------------------------------------------
void test_p4_3_video_background_sync_tint_cleanup_and_entrance_clip() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    const auto bindings_ptr = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    const auto& b = *bindings_ptr;

    auto ops_owned = std::make_unique<MockNodeOps>();
    auto* ops = ops_owned.get();
    CocosBridge bridge(std::move(ops_owned));
    P4UiApiHarness ui_harness(&bridge);

    P4TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 43;
    isolator.begin_gameplay_session("test_p4_3_vbg", &fake_scene);
    isolator.bind_result_run(&fake_scene, 430u, 43u, 2, 1u);

    MockNode* scene_node = ops->alloc_node("GameScene");
    MockNode* bg_layer = ops->alloc_node("BackgroundLayer");
    MockNode* static_bg = ops->alloc_node("bg");
    bg_layer->children.push_back(static_bg);
    static_bg->parent = bg_layer;
    static_bg->visible = true;

    const ArkNodeHandle scene_h = bridge.wrap_borrowed_node(scene_node, &fake_scene);
    const ArkNodeHandle bg_layer_h = bridge.wrap_borrowed_node(bg_layer, &fake_scene);
    const ArkNodeHandle static_bg_h = bridge.wrap_borrowed_node(static_bg, &fake_scene);
    (void)static_bg_h;

    // Minimal IGameplayPort shim for GraphicsMediaService video background creation
    struct MiniGameplayBridge final {
        ArkNodeHandle scene = kInvalidNodeHandle;
        ArkNodeHandle bg = kInvalidNodeHandle;
    } mgb{scene_h, bg_layer_h};

    GraphicsMediaService media(&bridge, nullptr, nullptr);
    GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, nullptr);

    NoteGroupRenderServiceConfig ncfg{};
    ncfg.isolator = &isolator;
    NoteGroupRenderService ngr(ncfg);
    ngr.set_bindings(bindings_ptr);
    ngr.set_active_run_context(&fake_scene, 430u);

    // Wire real GraphicsPostService depth-clip backend into NoteGroupRenderService (NO test setter!)
    NoteDepthClipBackend dc{};
    dc.ensure_program_state = [&](uint32_t mask, const float plane[4]) -> void* {
        return post.acquire_note_depth_clip_program_state(mask, plane);
    };
    dc.is_ready = [&]() -> bool { return post.is_note_depth_clip_ready(); };
    ngr.bind_depth_clip_backend(std::move(dc));
    ARK_CHECK((ngr.get_capabilities() & ARK_NOTE_GROUP_CAP_DEPTH_CLIP) != 0u);

    GameplayVisualsServiceConfig vcfg{};
    vcfg.isolator = &isolator;
    vcfg.cocos_bridge = &bridge;
    GameplayVisualsService visuals(vcfg);
    GameplayVisualsService::MockCameraBinding mock{};
    mock.scene = &fake_scene;
    mock.run_id = 430u;
    visuals.set_mock_camera_binding_for_test(mock);
    visuals.set_mock_native_targets_for_test({
        {ARK_VISUAL_TARGET_SCENE, scene_h},
        {ARK_VISUAL_TARGET_BACKGROUND, static_bg_h},
    });

    // Wire decoupled VideoBackground backend + AnomalyControl backend
    std::unordered_map<std::string, std::pair<std::string, ArkAnomalyControlPolicy>> anom_policies;
    IGameplayPort::VideoBackgroundBackend vb{};
    vb.attach = [&](std::string_view mod_id, std::string_view res, int32_t offset_ms) -> ArkNodeHandle {
        const ArkNodeHandle vh = bridge.create_sprite(mod_id, mgb.bg, res, 0);
        if (vh != kInvalidNodeHandle) {
            (void)bridge.set_visible(static_bg_h, false);
            visuals.notify_video_background_ready(vh);
        }
        (void)offset_ms;
        return vh;
    };
    double last_synced_target_ms = -1.0;
    float last_synced_rate = 0.0f;
    bool last_synced_paused = false;
    uint64_t synced_seeks = 0;
    vb.sync = [&](ArkNodeHandle vh, const ArkVideoBgState& st) -> bool {
        if (!bridge.is_valid(vh)) return false;
        last_synced_target_ms = std::max(0.0, st.source_ms + static_cast<double>(st.offset_ms));
        last_synced_rate = st.rate;
        last_synced_paused = (st.flags & ARK_VIDEO_BG_FLAG_PAUSED) != 0u;
        if (st.flags & ARK_VIDEO_BG_FLAG_SEEK) ++synced_seeks;
        const bool vis = (st.flags & ARK_VIDEO_BG_FLAG_VISIBLE) != 0u;
        (void)bridge.set_visible(vh, vis);
        (void)bridge.set_color(vh, {
            static_cast<uint8_t>((st.color_rgba >> 24) & 0xFFu),
            static_cast<uint8_t>((st.color_rgba >> 16) & 0xFFu),
            static_cast<uint8_t>((st.color_rgba >> 8) & 0xFFu)});
        (void)bridge.set_opacity(vh, static_cast<uint8_t>(st.color_rgba & 0xFFu));
        return true;
    };
    vb.release = [&](ArkNodeHandle vh) -> bool {
        const bool rm = bridge.remove_node(vh);
        (void)bridge.set_visible(static_bg_h, true);
        return rm;
    };
    vb.is_ready = []() { return true; };
    visuals.bind_video_background_backend(std::move(vb));

    IGameplayPort::AnomalyControlBackend ab{};
    ab.set_policy = [&](std::string_view mod_id, std::string_view pat, ArkAnomalyControlPolicy pol) -> bool {
        anom_policies[std::string(pat)] = {std::string(mod_id), pol};
        return true;
    };
    ab.unregister_mod = [&](std::string_view mod_id) {
        std::erase_if(anom_policies, [&](const auto& kv) { return kv.second.first == mod_id; });
    };
    ab.inspect_active = [](const void*) -> std::string { return "SpecialSceneTestify"; };
    ab.is_ready = []() { return true; };
    visuals.bind_anomaly_control_backend(std::move(ab));

    ARK_CHECK((visuals.get_capabilities() & ARK_GAMEPLAY_VISUALS_CAP_VIDEO_BG) != 0u);
    ARK_CHECK((visuals.get_capabilities() & ARK_GAMEPLAY_VISUALS_CAP_ANOMALY_CONTROL) != 0u);

    // ScGraph with BOTH videobg (animated RGBA tint + visibility) AND tg.1 NoteGroup
    const std::string json = R"([
      {"Type":"versioning","Properties":[0]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.const","Properties":[0]},
      {"Type":"channel.const","Properties":[128]},
      {"Type":"channel.const","Properties":[255]},
      {"Type":"channel.const","Properties":[64]},
      {"Type":"channel.const","Properties":[200]},
      {"Type":"channel.string.key","Properties":["0,default"]},
      {"Type":"videobg","Properties":[null,1,false,2,2,2,2,2,2,1,1,1,true,3,4,5,6,2,2,2,false,7,2,2,false,2,2,1,1]},
      {"Type":"tg.1","Properties":[null,1,true,2,2,2,2,2,2,1,1,1,false,4,4,4,4,2,2,2,false,2,2,2,2,2,1,1,1]}
    ])";
    ScGraph g;
    std::string err;
    ARK_CHECK(ScGraph::parse_sc_json(json, &g, &err));

    P4DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    ScNoteGroupAdapter ng_adapter;
    ng_adapter.bind_host_api(ctx, &ngr.api_table());
    ng_adapter.prepare(nullptr, &g, 2u, false);

    ScLayerRuntime layer_rt;
    layer_rt.bind_host_apis(ctx, &visuals.api_table(), &post.api_table(), &ui_harness.table);
    ARK_CHECK(layer_rt.bind_graph(&g));
    // Attach ScLayerRuntime BEFORE video exists -> videobg binds lazily!
    ARK_CHECK(layer_rt.attach_to_scene());
    ARK_CHECK(layer_rt.has_video_bg_controller());

    ScContext sc_ctx{};
    sc_ctx.timing = 1000.0;
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(layer_rt.update_frame(&g, true));

    // Now attach VideoBackground -> hides static bg, replays deferred videobg tint, AND auto-enables NoteGroup entrance clip!
    ScVideoBackgroundController vbg_ctrl;
    vbg_ctrl.bind_host_apis(ctx, &visuals.api_table(), &ngr.api_table(), &ng_adapter);
    ARK_CHECK(vbg_ctrl.attach("songs/demo/bg.mp4", 250));
    ARK_CHECK(vbg_ctrl.is_active());
    ARK_CHECK(!static_bg->visible); // Static bg hidden while video active!
    ARK_CHECK(vbg_ctrl.entrance_clip_auto_enabled());

    // Push NoteGroup state -> uploads real entrance depth-clip shader!
    ARK_CHECK(ng_adapter.sample_and_push(&g, true) == ARK_NOTE_GROUP_OK);
    ARK_CHECK((ngr.depth_clip_mask() & ARK_NOTE_DEPTH_CLIP_ENTRANCE_PLANE) != 0u);
    ARK_CHECK(post.inspect_depth_clip_state().compile_count == 1u);
    ARK_CHECK(near_f(post.inspect_depth_clip_state().last_plane[3], 10000.0f));

    // Verify ArcSegment visit receives real depth-clip shader & restores original on exit!
    P4SyntheticLogicNoteBuf logic_arc;
    bindings::LogicNoteView(logic_arc.ptr(), b).set_timing_group_idx(1);
    P4SyntheticNodeBuf seg, lface, rface;
    seg.init_default(b); lface.init_default(b); rface.init_default(b);
    int orig_shader = 77;
    bindings::CocosNodeView(lface.ptr(), b).set_gl_program_state(&orig_shader);
    bindings::CocosNodeView(rface.ptr(), b).set_gl_program_state(&orig_shader);
    auto write_ptr = [&](P4SyntheticNodeBuf& obj, size_t off, void* p) {
        std::memcpy(obj.bytes.data() + off, &p, sizeof(p));
    };
    write_ptr(seg, b.gameplay.arc_segment_left_face_offset, lface.ptr());
    write_ptr(seg, b.gameplay.arc_segment_right_face_offset, rface.ptr());
    write_ptr(seg, b.gameplay.arc_segment_logic_note_offset, logic_arc.ptr());

    static void* s_seen_shader = nullptr;
    s_seen_shader = nullptr;
    auto check_visit = +[](void* self, void*, const float*, uint32_t, uint16_t mask) {
        ARK_CHECK(mask == 0x104u);
        const auto& base_b = bindings::ResolvedBindings::baseline();
        s_seen_shader = bindings::ArcMeshSegmentView(self, base_b).left_face().gl_program_state();
    };
    float pid[16];
    identity_mat16(pid);
    int fake_track = 1;
    ngr.on_track_layer_visit_begin(&fake_track, 0x104u);
    ngr.handle_arc_segment_visit(seg.ptr(), nullptr, pid, 0u, 0x104u, check_visit);
    ngr.on_track_layer_visit_end(&fake_track);
    ARK_CHECK(s_seen_shader != nullptr && s_seen_shader != &orig_shader);
    ARK_CHECK(bindings::CocosNodeView(lface.ptr(), b).gl_program_state() == &orig_shader);

    // Resolve videobg target & verify source-time sync (play, 0.5x/1.5x rate, pause, forward + backward seek)
    ArkNativeVisualTargetHandle resolved_vbg{};
    resolved_vbg.struct_size = sizeof(resolved_vbg);
    ARK_CHECK(visuals.api_table().resolve_native_visual_target(
                  ctx, ARK_VISUAL_TARGET_NONE, "videobg", &resolved_vbg) == ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(resolved_vbg.node_handle == vbg_ctrl.handle().node_handle);

    bool vbg_vis = true;
    uint32_t vbg_rgba = 0xFFFFFFFFu;
    ARK_CHECK(layer_rt.video_bg_visual_state(vbg_vis, vbg_rgba));
    ARK_CHECK(vbg_vis && ((vbg_rgba >> 24) & 0xFFu) == 128u && (vbg_rgba & 0xFFu) == 200u);

    ARK_CHECK(vbg_ctrl.sync_frame(1000.0, 1.0f, false, false, vbg_vis, vbg_rgba));
    ARK_CHECK(std::fabs(last_synced_target_ms - 1250.0) < 1e-3 && near_f(last_synced_rate, 1.0f) && !last_synced_paused);
    // Pause
    ARK_CHECK(vbg_ctrl.sync_frame(1000.0, 1.0f, true, false, vbg_vis, vbg_rgba));
    ARK_CHECK(last_synced_paused);
    // Rate change 0.5x & 1.5x
    ARK_CHECK(vbg_ctrl.sync_frame(1020.0, 0.5f, false, false, vbg_vis, vbg_rgba));
    ARK_CHECK(near_f(last_synced_rate, 0.5f));
    ARK_CHECK(vbg_ctrl.sync_frame(1060.0, 1.5f, false, false, vbg_vis, vbg_rgba));
    ARK_CHECK(near_f(last_synced_rate, 1.5f));
    const uint64_t seeks_before = synced_seeks;
    // Forward seek jump (+5000ms) & backward rewind (-4000ms)
    ARK_CHECK(vbg_ctrl.sync_frame(6060.0, 1.0f, false, false, vbg_vis, vbg_rgba));
    ARK_CHECK(synced_seeks == seeks_before + 1u && std::fabs(last_synced_target_ms - 6310.0) < 1e-3);
    ARK_CHECK(vbg_ctrl.sync_frame(2060.0, 1.0f, false, true, vbg_vis, vbg_rgba));
    ARK_CHECK(synced_seeks == seeks_before + 2u && std::fabs(last_synced_target_ms - 2310.0) < 1e-3);

    // Lightweight AnomalyHookService C-ABI policy + inspect + unregister cleanup
    ARK_CHECK(visuals.api_table().set_anomaly_policy(ctx, "SpecialSceneTestify", ARK_ANOMALY_POLICY_SUPPRESS) ==
              ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(anom_policies.contains("SpecialSceneTestify") &&
              anom_policies["SpecialSceneTestify"].second == ARK_ANOMALY_POLICY_SUPPRESS);
    char anom_buf[64]{};
    size_t anom_len = 0;
    ARK_CHECK(visuals.api_table().inspect_active_anomaly(ctx, anom_buf, sizeof(anom_buf), &anom_len) ==
              ARK_GAMEPLAY_VISUALS_OK);
    ARK_CHECK(std::string_view(anom_buf, anom_len) == "SpecialSceneTestify");

    // Teardown: destroys video node, restores static bg visibility, clears entrance depth clip & anomaly policies!
    const ArkNodeHandle old_vh = vbg_ctrl.handle().node_handle;
    vbg_ctrl.release();
    ARK_CHECK(!vbg_ctrl.is_active());
    ARK_CHECK(!bridge.is_valid(old_vh));
    ARK_CHECK(static_bg->visible);
    ARK_CHECK(!vbg_ctrl.entrance_clip_auto_enabled());
    visuals.api_table().unregister_mod("test.caller");
    ARK_CHECK(anom_policies.empty());
    ng_adapter.end_session();
    layer_rt.teardown();
}

// -----------------------------------------------------------------------------
// P4-3b: Legacy specialscene.json v1 adapter (on_setup, events, set_background,
//        set_jacket_visibility, set_shader_uniform target+shortcut, exact rewind
//        state reconstruction, 100% end_song cleanup & path traversal rejection)
// -----------------------------------------------------------------------------
void test_p4_3_legacy_specialscene_v1_rewind_and_cleanup() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol_ext;

    auto ops_owned = std::make_unique<MockNodeOps>();
    auto* ops = ops_owned.get();
    CocosBridge bridge(std::move(ops_owned));

    P4TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 44;
    isolator.begin_gameplay_session("test_p4_3_legacy", &fake_scene);
    isolator.bind_result_run(&fake_scene, 440u, 44u, 2, 1u);

    MockNode* jacket_node = ops->alloc_node("jacket");
    MockNode* hud_node = ops->alloc_node("hud");
    MockNode* bg_node = ops->alloc_node("bg");
    const ArkNodeHandle jacket_h = bridge.wrap_borrowed_node(jacket_node, &fake_scene);
    const ArkNodeHandle hud_h = bridge.wrap_borrowed_node(hud_node, &fake_scene);
    const ArkNodeHandle bg_h = bridge.wrap_borrowed_node(bg_node, &fake_scene);

    GameplayVisualsServiceConfig vcfg{};
    vcfg.isolator = &isolator;
    vcfg.cocos_bridge = &bridge;
    GameplayVisualsService visuals(vcfg);
    GameplayVisualsService::MockCameraBinding mock{};
    mock.scene = &fake_scene;
    mock.run_id = 440u;
    visuals.set_mock_camera_binding_for_test(mock);
    visuals.set_mock_native_targets_for_test({
        {ARK_VISUAL_TARGET_JACKET, jacket_h},
        {ARK_VISUAL_TARGET_HUD, hud_h},
        {ARK_VISUAL_TARGET_BACKGROUND, bg_h},
    });
    GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, nullptr);

    P4DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    ScLegacySpecialSceneAdapter legacy;
    legacy.bind_host_apis(ctx, &visuals.api_table(), nullptr, &post.api_table());

    // Security redline: reject traversal & forbidden executable extensions
    std::string err;
    ARK_CHECK(!ScLegacySpecialSceneAdapter::sanitize_resource_path("demo", "../secret.png", &err).has_value());
    ARK_CHECK(!ScLegacySpecialSceneAdapter::sanitize_resource_path("demo", "/etc/passwd", &err).has_value());
    ARK_CHECK(!ScLegacySpecialSceneAdapter::sanitize_resource_path("demo", "./payload.so", &err).has_value());
    auto ok_path = ScLegacySpecialSceneAdapter::sanitize_resource_path("demo", "./bg_alt.jpg", &err);
    ARK_CHECK(ok_path && *ok_path == "songs/demo/bg_alt.jpg");

    const std::string spec_json = R"({
      "version": 1,
      "on_setup": [
        {"op": "set_background", "file": "./bg_intro.jpg"},
        {"op": "set_jacket_visibility", "enabled": false}
      ],
      "events": [
        {"at_ms": 500, "actions": [
          {"op": "screen_shader", "key": "glitch", "shader": "./glitch.fsh", "uniforms": {"u_strength": 0.25}},
          {"op": "show_hud", "enabled": false}
        ]},
        {"at_ms": 1000, "actions": [
          {"op": "set_background", "file": "./bg_drop.jpg"},
          {"op": "set_shader_uniform", "target": "bg", "uniform": "u_intensity", "value": 0.85},
          {"op": "set_jacket_visibility", "enabled": true}
        ]},
        {"at_ms": 2000, "op": "clear_screen_shader"}
      ]
    })";

    err.clear();
    ARK_CHECK(legacy.load_json("demo_v1", spec_json, &err));
    ARK_CHECK(legacy.begin_song("demo_v1"));
    {
        const auto st = legacy.inspect_state();
        ARK_CHECK(st.background_file == "songs/demo_v1/bg_intro.jpg");
        ARK_CHECK(!st.jacket_visible && !jacket_node->visible);
        ARK_CHECK(st.hud_visible && hud_node->visible);
    }

    // Advance to 600ms: screen_shader active, hud hidden
    ARK_CHECK(legacy.tick_song(600) == 2u);
    {
        const auto st = legacy.inspect_state();
        ARK_CHECK(st.active_screen_shader == "glitch");
        ARK_CHECK(!st.hud_visible && !hud_node->visible);
        ARK_CHECK(near_f(st.shader_floats.at("u_strength"), 0.25f));
    }

    // Advance to 1200ms: drop background, target+shortcut uniform, jacket restored
    ARK_CHECK(legacy.tick_song(1200) == 3u);
    {
        const auto st = legacy.inspect_state();
        ARK_CHECK(st.background_file == "songs/demo_v1/bg_drop.jpg");
        ARK_CHECK(st.jacket_visible && jacket_node->visible);
        ARK_CHECK(near_f(st.shader_floats.at("bg:u_intensity"), 0.85f));
    }

    // Rewind backward to 700ms: MUST reconstruct EXACT state at 700ms (bg_intro, glitch active, hud hidden, jacket hidden, no bg:u_intensity!)
    ARK_CHECK(legacy.tick_song(700) >= 4u);
    {
        const auto st = legacy.inspect_state();
        ARK_CHECK(st.rewind_rebuild_count == 1u);
        ARK_CHECK(st.background_file == "songs/demo_v1/bg_intro.jpg");
        ARK_CHECK(st.active_screen_shader == "glitch");
        ARK_CHECK(!st.hud_visible && !hud_node->visible);
        ARK_CHECK(!st.jacket_visible && !jacket_node->visible);
        ARK_CHECK(!st.shader_floats.contains("bg:u_intensity"));
    }

    // end_song(): 100% baseline cleanup (hud & jacket visible, shader cleared, hosted targets released!)
    legacy.end_song();
    {
        const auto st = legacy.inspect_state();
        ARK_CHECK(!st.active);
        ARK_CHECK(st.cleanup_count == 1u);
        ARK_CHECK(st.hud_visible && hud_node->visible);
        ARK_CHECK(st.jacket_visible && jacket_node->visible);
        ARK_CHECK(st.active_screen_shader.empty());
        ARK_CHECK(visuals.hosted_target_count() == 0u);
    }
}

// -----------------------------------------------------------------------------
// P4 Offline isolation write gates + Real RuntimeHost C11 & C++20 verification
// -----------------------------------------------------------------------------
void test_p4_offline_isolation_gates_and_c11_cpp20_consumers() {
    using namespace ark::runtime;

    auto ops_owned = std::make_unique<MockNodeOps>();
    auto* ops = ops_owned.get();
    CocosBridge bridge(std::move(ops_owned));
    P4TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_STANDARD);
    isolator.hooks_ready = true;
    int fake_scene = 45;
    isolator.begin_gameplay_session("test_p4_iso", &fake_scene);
    isolator.bind_result_run(&fake_scene, 450u, 45u, 2, 1u);

    MockNode* root_node = ops->alloc_node("root");
    const ArkNodeHandle root_h = bridge.wrap_borrowed_node(root_node, &fake_scene);

    GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, nullptr);
    P4AudioHarness audio_h(&isolator);
    ARK_CHECK(audio_h.api != nullptr);
    GameplayVisualsServiceConfig vcfg{};
    vcfg.isolator = &isolator;
    vcfg.cocos_bridge = &bridge;
    GameplayVisualsService visuals(vcfg);

    P4DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    const auto& papi = post.api_table();
    const auto& aapi = *audio_h.api;
    const auto& vapi = visuals.api_table();

    uint32_t sup = 0;
    uint64_t pass_id = 0;
    ArkPostProcessState pstate{};
    pstate.struct_size = sizeof(pstate);
    uint64_t fft_lease = 0;
    ArkNativeVisualTargetHandle vh{};
    vh.struct_size = sizeof(vh);
    ArkVideoBgState vbst{};
    vbst.struct_size = sizeof(vbst);

    // Every single new Phase 4 write C-ABI MUST fail closed with OFFLINE_REQUIRED / NOT_OFFLINE!
    for (int mode_pass = 0; mode_pass < 2; ++mode_pass) {
        if (mode_pass == 0) {
            isolator.set_sandbox_mode(ARK_SANDBOX_STANDARD);
            isolator.hooks_ready = true;
        } else {
            isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
            isolator.hooks_ready = false; // Offline without isolation hooks ready MUST STILL fail!
        }
        ARK_CHECK(papi.post_attach(ctx, root_h, ARK_POST_Z_BEFORE_HUD, ARK_POST_EFFECT_CORE_7, &sup, &pass_id) ==
                  ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
        ARK_CHECK(papi.post_update(ctx, 1u, &pstate, false) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
        ARK_CHECK(papi.post_release(ctx, 1u) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
        ARK_CHECK(papi.set_handle_color(ctx, root_h, 255, 0, 0) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
        ARK_CHECK(papi.set_node_grab_pass_enabled(ctx, root_h, true) == ARK_GRAPHICS_POST_OFFLINE_REQUIRED);
        ARK_CHECK(aapi.acquire_bgm_fft(ctx, &fft_lease) == ARK_AUDIO_ERR_NOT_OFFLINE);
        ARK_CHECK(vapi.attach_video_background(ctx, "bg.mp4", 0, &vh) == ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED);
        ARK_CHECK(vapi.sync_video_background(ctx, &vh, &vbst) == ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED);
        ARK_CHECK(vapi.release_video_background(ctx, &vh) == ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED);
        ARK_CHECK(vapi.set_anomaly_policy(ctx, "*", ARK_ANOMALY_POLICY_SUPPRESS) ==
                  ARK_GAMEPLAY_VISUALS_OFFLINE_REQUIRED);
    }

    // Boot real RuntimeHost -> verify decoupled SpecialSceneTimelineEngine in AnomalyModule,
    // real C11 layout/field checks, and independent C++20 SDK consumers!
    const auto temp_root = files::make_temp_dir("p4_sdk_consumer");
    RuntimeHost host;
    auto cfg = make_test_runtime_config(temp_root);
    const auto summary = host.start(std::move(cfg));
    ARK_CHECK(summary.error.empty() && host.is_started());

    const ArkHostAPI& host_api = host.loader()->host_api();
    ArkModApiExport gp_exp{}, v_exp{}, n_exp{}, a_exp{};
    ARK_CHECK(host.loader()->mod_bus().import_native_api(
        ARK_GRAPHICS_POST_API_MOD_ID, ARK_GRAPHICS_POST_API_NAME, ARK_GRAPHICS_POST_API_VERSION, &gp_exp));
    ARK_CHECK(host.loader()->mod_bus().import_native_api(
        ARK_GAMEPLAY_VISUALS_API_MOD_ID, ARK_GAMEPLAY_VISUALS_API_NAME, ARK_GAMEPLAY_VISUALS_API_VERSION, &v_exp));
    ARK_CHECK(host.loader()->mod_bus().import_native_api(
        ARK_NOTE_GROUP_RENDER_API_MOD_ID, ARK_NOTE_GROUP_RENDER_API_NAME, ARK_NOTE_GROUP_RENDER_API_VERSION, &n_exp));
    ARK_CHECK(host.loader()->mod_bus().import_native_api(
        ARK_AUDIO_API_MOD_ID, ARK_AUDIO_API_NAME, ARK_AUDIO_API_VERSION, &a_exp));

    const auto* gp_api = static_cast<const ArkGraphicsPostAPI*>(gp_exp.api_table);
    const auto* v_api = static_cast<const ArkGameplayVisualsAPI*>(v_exp.api_table);
    const auto* n_api = static_cast<const ArkNoteGroupRenderAPI*>(n_exp.api_table);
    const auto* au_api = static_cast<const ArkAudioAPI*>(a_exp.api_table);
    ARK_CHECK(ark_c11_phase3_graphics_post_abi_smoke_check(gp_api) == ARK_GRAPHICS_POST_API_VERSION);
    ARK_CHECK(ark_c11_phase2_visuals_abi_smoke_check(v_api, n_api) ==
              (ARK_GAMEPLAY_VISUALS_API_VERSION | ARK_NOTE_GROUP_RENDER_API_VERSION));
    ARK_CHECK(ark_c11_phase4_audio_fft_abi_smoke_check(au_api) == ARK_AUDIO_API_VERSION);

    const auto context = host.loader()->contexts().issue_context("p4.cpp20.consumer");
    ARK_CHECK(context && context->token != nullptr);
    ARK_CHECK(ark_test_cpp_p2_visuals_and_notegroup(&host_api, context->token) == 0);
    ARK_CHECK(ark_test_cpp_p3_graphics_post(&host_api, context->token) == 0);
    ARK_CHECK(ark_test_cpp_p4_audio_fft(&host_api, context->token) == 0);

    host.shutdown();
    std::error_code ec;
    std::filesystem::remove_all(temp_root, ec);
}

// -----------------------------------------------------------------------------
// P4 120Hz combined hot-path zero-allocation verification (1,000 frames):
// ScGraph + PostProcess + FFT + VideoBackground + NoteGroup + SelfLayers == 0 allocs!
// -----------------------------------------------------------------------------
void test_p4_120hz_zero_alloc_hot_path_1000_frames() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    const std::string json = R"([
      {"Type":"versioning","Properties":[0]},
      {"Type":"channel.const","Properties":[1]},
      {"Type":"channel.const","Properties":[0]},
      {"Type":"channel.const","Properties":[255]},
      {"Type":"channel.key","Properties":["0,0.1,l","1000,0.9,l"]},
      {"Type":"channel.fft","Properties":[0,7,0.0,1.0,0.5,1.0]},
      {"Type":"channel.string.key","Properties":["0,default"]},
      {"Type":"bloom","Properties":[true,true,false,false,false,false,false,false,4,4,4,1,1,2,3,3,3,3,2,2,2,false]},
      {"Type":"vignette","Properties":[true,false,false,true,false,false,2,2,2,2,2,2,2,4,4,4,4,1,false]},
      {"Type":"tg.1","Properties":[null,1,true,5,2,2,2,2,2,1,1,1,false,3,3,3,3,2,2,2,false,2,2,2,2,2,1,1,1]},
      {"Type":"sprite.fx.png,default,overlay,0.5,0.5,repeat","Properties":[null,1,true,4,2,2,2,2,2,1,1,1,true,3,3,3,3,2,2,2,false,6,2,2,true,4,2,1,1]}
    ])";
    ScGraph g;
    std::string err;
    ARK_CHECK(ScGraph::parse_sc_json(json, &g, &err));

    auto ops_owned = std::make_unique<MockNodeOps>();
    auto* ops = ops_owned.get();
    CocosBridge bridge(std::move(ops_owned));
    P4UiApiHarness ui_harness(&bridge);

    P4TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 46;
    isolator.begin_gameplay_session("test_p4_120hz", &fake_scene);
    isolator.bind_result_run(&fake_scene, 460u, 46u, 2, 1u);

    MockNode* scene_node = ops->alloc_node("GameScene");
    MockNode* bg_layer = ops->alloc_node("BackgroundLayer");
    const ArkNodeHandle scene_h = bridge.wrap_borrowed_node(scene_node, &fake_scene);
    const ArkNodeHandle bg_h = bridge.wrap_borrowed_node(bg_layer, &fake_scene);

    GameplayVisualsServiceConfig vcfg{};
    vcfg.isolator = &isolator;
    vcfg.cocos_bridge = &bridge;
    GameplayVisualsService visuals(vcfg);
    GameplayVisualsService::MockCameraBinding mock{};
    mock.scene = &fake_scene;
    mock.run_id = 460u;
    visuals.set_mock_camera_binding_for_test(mock);
    visuals.set_mock_native_targets_for_test({
        {ARK_VISUAL_TARGET_SCENE, scene_h},
        {ARK_VISUAL_TARGET_SCREEN_CANVAS, scene_h},
        {ARK_VISUAL_TARGET_WORLD_CANVAS, scene_h},
        {ARK_VISUAL_TARGET_BACKGROUND, bg_h},
    });
    IGameplayPort::VideoBackgroundBackend vb{};
    vb.attach = [&](std::string_view mod_id, std::string_view res, int32_t) -> ArkNodeHandle {
        return bridge.create_sprite(mod_id, bg_h, res, 0);
    };
    vb.sync = [&](ArkNodeHandle vh, const ArkVideoBgState&) -> bool {
        return bridge.is_valid(vh);
    };
    vb.release = [&](ArkNodeHandle vh) -> bool { return bridge.remove_node(vh); };
    vb.is_ready = []() { return true; };
    visuals.bind_video_background_backend(std::move(vb));

    GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, nullptr);
    P4AudioHarness audio_h(&isolator);
    auto& audio = audio_h.audio;
    ARK_CHECK(audio_h.api != nullptr);
    std::array<float, 512> spec{};
    spec.fill(0.5f);
    audio.set_test_fft_spectrum(spec.data(), 512u);

    NoteGroupRenderServiceConfig ncfg{};
    ncfg.isolator = &isolator;
    NoteGroupRenderService ngr(ncfg);
    ngr.set_bindings(std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline()));
    ngr.set_active_run_context(&fake_scene, 460u);

    P4DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    ScPostProcessAdapter post_adapter;
    post_adapter.bind_host_apis(ctx, &visuals.api_table(), &post.api_table());
    ARK_CHECK(post_adapter.bind_graph(&g));
    ARK_CHECK(post_adapter.attach_to_scene());

    ScFftAdapter fft_adapter;
    fft_adapter.bind_host_api(ctx, audio_h.api);
    ARK_CHECK(fft_adapter.bind_graph(&g));

    ScNoteGroupAdapter ng_adapter;
    ng_adapter.bind_host_api(ctx, &ngr.api_table());
    ng_adapter.prepare(nullptr, &g, 2u, false);

    ScLayerRuntime layer_rt;
    layer_rt.bind_host_apis(ctx, &visuals.api_table(), &post.api_table(), &ui_harness.table);
    ARK_CHECK(layer_rt.bind_graph(&g));
    ARK_CHECK(layer_rt.attach_to_scene());

    ScVideoBackgroundController vbg_ctrl;
    vbg_ctrl.bind_host_apis(ctx, &visuals.api_table(), &ngr.api_table(), &ng_adapter);
    ARK_CHECK(vbg_ctrl.attach("songs/hot/bg.mp4", 0));

    // Warm-up frame
    ScContext sc_ctx{};
    sc_ctx.timing = 0.0;
    sc_ctx.userdata = &fft_adapter;
    sc_ctx.fft_at = &ScFftAdapter::sc_context_fft_callback;
    audio.advance_fft_frame();
    ARK_CHECK(g.sample(sc_ctx));
    ARK_CHECK(post_adapter.update_frame(&g, true));
    ARK_CHECK(ng_adapter.sample_and_push(&g, true) == ARK_NOTE_GROUP_OK);
    ARK_CHECK(layer_rt.update_frame(&g, true));
    ARK_CHECK(vbg_ctrl.sync_frame(0.0, 1.0f, false, true));

    // 1,000 consecutive 120Hz frames: STRICTLY 0 heap allocations!
    sc_test_begin_alloc_counting();
    for (int frame = 1; frame <= 1000; ++frame) {
        const double t_ms = static_cast<double>(frame);
        sc_ctx.timing = t_ms;
        audio.advance_fft_frame();
        ARK_CHECK(g.sample(sc_ctx));
        ARK_CHECK(post_adapter.update_frame(&g, false));
        ARK_CHECK(ng_adapter.sample_and_push(&g, false) == ARK_NOTE_GROUP_OK);
        ARK_CHECK(layer_rt.update_frame(&g, false));
        ARK_CHECK(vbg_ctrl.sync_frame(t_ms, 1.0f, false, false));
    }
    const uint64_t hot_allocs = sc_test_end_alloc_counting();
    ARK_CHECK(hot_allocs == 0u);

    vbg_ctrl.release();
    post_adapter.teardown();
    fft_adapter.teardown();
    ng_adapter.end_session();
    layer_rt.teardown();
}

// -----------------------------------------------------------------------------
// Merged Phase 4 Fixes Verification:
//  - FIX-05: real depth-clip backend readiness, compile fail-closed, renderer recreate rebuild
//  - FIX-06 (A/B/C/D/E): explicit GL_ZERO blend, GrabPass scratch capture, glBlendEquation
//            probe/apply/restore, ARM gl_LastFragColorARM + compile-fail recovery, default UV
//  - FIX-13: self-created Sprite/Image RGB tint preserving opacity
//  - FIX-15: 2 consecutive renderer recreates -> 0 re-rasterizations, bitmap re-upload,
//            UV/uniform replay, fail-closed retry after transient upload failure
// -----------------------------------------------------------------------------
void test_p4_merged_fixes_render_clip_blend_color_and_recreate() {
    using namespace ark::runtime;
    using namespace ark_scenecontrol;
    using namespace ark_scenecontrol_ext;

    auto ops_owned = std::make_unique<MockNodeOps>();
    auto* ops = ops_owned.get();
    CocosBridge bridge(std::move(ops_owned));
    P4UiApiHarness ui_harness(&bridge);

    P4TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 47;
    isolator.begin_gameplay_session("test_p4_fixes", &fake_scene);
    isolator.bind_result_run(&fake_scene, 470u, 47u, 2, 1u);

    MockNode* scene_node = ops->alloc_node("GameScene");
    const ArkNodeHandle scene_h = bridge.wrap_borrowed_node(scene_node, &fake_scene);

    GameplayVisualsServiceConfig vcfg{};
    vcfg.isolator = &isolator;
    vcfg.cocos_bridge = &bridge;
    GameplayVisualsService visuals(vcfg);
    GameplayVisualsService::MockCameraBinding mock{};
    mock.scene = &fake_scene;
    mock.run_id = 470u;
    visuals.set_mock_camera_binding_for_test(mock);
    visuals.set_mock_native_targets_for_test({
        {ARK_VISUAL_TARGET_SCENE, scene_h},
        {ARK_VISUAL_TARGET_SCREEN_CANVAS, scene_h},
        {ARK_VISUAL_TARGET_WORLD_CANVAS, scene_h},
    });

    P4DummyModCtx dummy_ctx{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy_ctx);

    // --- 1. FIX-06-C & FIX-06-D: Real GLES capability probing (GLES 2.0 w/o minmax vs GLES 3.0 + ARM FBFetch) ---
    {
        MockGlesState gl2_no_ext{};
        gl2_no_ext.version = "OpenGL ES 2.0 Mock";
        gl2_no_ext.extensions = "";
        MockGlesState::s_cur = &gl2_no_ext;

        GraphicsPostService post2(&bridge, nullptr, &isolator, nullptr, nullptr);
        post2.set_gl_proc_loader(&MockGlesState::proc_loader);
        ARK_CHECK((post2.get_capabilities() & ARK_GRAPHICS_POST_CAP_BLEND_EQUATION) == 0u);
        ARK_CHECK((post2.get_capabilities() & ARK_GRAPHICS_POST_CAP_FB_FETCH) == 0u);
        ARK_CHECK((post2.get_capabilities() & ARK_GRAPHICS_POST_CAP_FB_FETCH_ARM) == 0u);
        ARK_CHECK((post2.get_capabilities() & ARK_GRAPHICS_POST_CAP_GRAB_PASS) != 0u);

        // FIX-06-A: explicit (GL_ONE=1, GL_ZERO=0) blend func MUST NOT be replaced with default!
        ArkSpriteCreateDesc sd{};
        sd.struct_size = sizeof(sd);
        sd.flags = ARK_SPRITE_CREATE_EXPLICIT_BLEND;
        sd.blend_src = 1u; // GL_ONE
        sd.blend_dst = 0u; // GL_ZERO
        uint64_t sh = 0;
        ARK_CHECK(post2.create_textured_sprite(ctx, scene_h, "img/a.png", &sd, &sh) == ARK_GRAPHICS_POST_OK);
        const auto rec = post2.inspect_handle(sh);
        ARK_CHECK(rec && rec->blend_src == 1u && rec->blend_dst == 0u);
        // GL_MIN rejected when extension unavailable!
        ARK_CHECK(post2.set_node_blend_equation(ctx, sh, ARK_BLEND_EQ_MIN) == ARK_GRAPHICS_POST_UNSUPPORTED);
        ARK_CHECK(post2.destroy_node(ctx, sh) == ARK_GRAPHICS_POST_OK);

        // Now probe ARM FBFetch + GL_EXT_blend_minmax
        MockGlesState gl_arm{};
        gl_arm.version = "OpenGL ES 3.0 Mali";
        gl_arm.extensions = "GL_EXT_blend_minmax GL_ARM_shader_framebuffer_fetch";
        MockGlesState::s_cur = &gl_arm;

        GraphicsPostService post_arm(&bridge, nullptr, &isolator, nullptr, nullptr);
        post_arm.set_gl_proc_loader(&MockGlesState::proc_loader);
        ARK_CHECK((post_arm.get_capabilities() & ARK_GRAPHICS_POST_CAP_BLEND_EQUATION) != 0u);
        ARK_CHECK((post_arm.get_capabilities() & ARK_GRAPHICS_POST_CAP_FB_FETCH) == 0u);
        ARK_CHECK((post_arm.get_capabilities() & ARK_GRAPHICS_POST_CAP_FB_FETCH_ARM) != 0u);

        // ARM fragment shader MUST emit gl_LastFragColorARM (not gl_LastFragData[0])!
        const std::string arm_frag = build_blend_fragment_shader(
            ScBlendMode::Overlay, ScBlendStrategy::FramebufferFetchSinglePass, /*arm_fbfetch=*/true);
        ARK_CHECK(arm_frag.find("GL_ARM_shader_framebuffer_fetch") != std::string::npos);
        ARK_CHECK(arm_frag.find("gl_LastFragColorARM") != std::string::npos);
        ARK_CHECK(arm_frag.find("gl_LastFragData") == std::string::npos);

        // Verify glBlendEquation apply & restore around managed node draw!
        uint64_t mh = 0;
        ARK_CHECK(post_arm.create_textured_sprite(ctx, scene_h, "img/m.png", &sd, &mh) == ARK_GRAPHICS_POST_OK);
        ARK_CHECK(post_arm.set_node_blend_equation(ctx, mh, ARK_BLEND_EQ_MIN) == ARK_GRAPHICS_POST_OK);
        uint32_t seen_eq_during_draw = 0;
        ARK_CHECK(post_arm.execute_managed_node_draw(mh, nullptr, [&]() {
            seen_eq_during_draw = gl_arm.blend_equation;
        }));
        ARK_CHECK(seen_eq_during_draw == ARK_BLEND_EQ_MIN);
        ARK_CHECK(gl_arm.blend_equation == ARK_BLEND_EQ_ADD); // Restored immediately!
        ARK_CHECK(post_arm.destroy_node(ctx, mh) == ARK_GRAPHICS_POST_OK);
        MockGlesState::s_cur = nullptr;
    }

    // --- 2. FIX-06-B/D/E + FIX-13 + FIX-15: GrabPass, compile-fail fallback, default UV, RGB tint & recreate ---
    {
        MockGlesState gl_gp{};
        gl_gp.version = "OpenGL ES 3.0 Mock";
        gl_gp.extensions = "GL_EXT_blend_minmax";
        MockGlesState::s_cur = &gl_gp;

        GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, nullptr);
        post.set_gl_proc_loader(&MockGlesState::proc_loader);
        uint64_t gp_flushes = 0;
        post.set_renderer_flush_hook_for_test([&](void*) { ++gp_flushes; });

        // Image 0: Overlay on Screen/Default (global_z==0), NO Texture module, colored RGB=(200,100,50), A=180
        // Text  1: Static rich text (unchanged across 2 renderer recreates!)
        // Sprite 2: UV-transformed sprite with constant UV=(0.25, 0.5, 2.0, 3.0)
        const std::string json = R"([
          {"Type":"versioning","Properties":[0]},
          {"Type":"channel.const","Properties":[1]},
          {"Type":"channel.const","Properties":[0]},
          {"Type":"channel.const","Properties":[200]},
          {"Type":"channel.const","Properties":[100]},
          {"Type":"channel.const","Properties":[50]},
          {"Type":"channel.const","Properties":[180]},
          {"Type":"channel.const","Properties":[0.25]},
          {"Type":"channel.const","Properties":[0.5]},
          {"Type":"channel.const","Properties":[2.0]},
          {"Type":"channel.const","Properties":[3.0]},
          {"Type":"channel.text.constant","Properties":["<b>SurviveRecreate</b>"]},
          {"Type":"channel.string.key","Properties":["0,default"]},
          {"Type":"image.ov.png,overlay,overlay,0.5,0.5,clamp","Properties":[null,1,false,2,2,2,2,2,2,1,1,1,true,3,4,5,6,2,2,2,false,2,2,2,2,2,2,2,2]},
          {"Type":"text.default,40,1.0,middlecenter,overlay","Properties":[null,1,false,2,2,2,2,2,2,1,1,1,false,3,3,3,3,2,2,2,true,2,2,11,"",false,2,2,2,2,2,2,2,2]},
          {"Type":"sprite.uv.png,default,overlay,0.5,0.5,repeat","Properties":[null,1,false,2,2,2,2,2,2,1,1,1,false,3,3,3,3,2,2,2,false,12,2,2,true,7,8,9,10]}
        ])";
        ScGraph g;
        std::string err;
        ARK_CHECK(ScGraph::parse_sc_json(json, &g, &err));

        ScLayerRuntime rt;
        rt.bind_host_apis(ctx, &visuals.api_table(), &post.api_table(), &ui_harness.table);
        ARK_CHECK(rt.bind_graph(&g));
        ARK_CHECK(rt.attach_to_scene());

        ScContext sc_ctx{};
        sc_ctx.timing = 0.0;
        ARK_CHECK(g.sample(sc_ctx));
        ARK_CHECK(rt.update_frame(&g, true));

        ScLayerRuntime::NodeInspection ov_ni{}, txt_ni{}, uv_ni{};
        ARK_CHECK(rt.inspect_node(0, ov_ni));
        ARK_CHECK(rt.inspect_node(1, txt_ni));
        ARK_CHECK(rt.inspect_node(2, uv_ni));

        // FIX-06-B + E: GrabPass active, default u_arkUvTransform=(0,0,1,1) initialized even without Texture module!
        ARK_CHECK(ov_ni.blend_plan.strategy == ScBlendStrategy::GrabPassScratch);
        auto ov_rec = post.inspect_handle(ov_ni.node_handle);
        ARK_CHECK(ov_rec && ov_rec->grab_pass_enabled);
        ARK_CHECK(ov_rec->uniform_vec4s.contains("u_arkUvTransform"));
        const auto uv0 = ov_rec->uniform_vec4s.at("u_arkUvTransform");
        ARK_CHECK(near_f(uv0[0], 0.0f) && near_f(uv0[1], 0.0f) && near_f(uv0[2], 1.0f) && near_f(uv0[3], 1.0f));
        ARK_CHECK(post.execute_managed_node_draw(ov_ni.node_handle, nullptr, []() {}));
        ARK_CHECK(gp_flushes == 1u && gl_gp.copy_tex_calls == 1u);
        ov_rec = post.inspect_handle(ov_ni.node_handle);
        ARK_CHECK(ov_rec->grab_capture_count == 1u && ov_rec->uniform_ints.at("u_arkGrabTex") == 1);

        // FIX-13: Self-created Image RGB color written while preserving opacity!
        ARK_CHECK(ov_rec->color_r == 200u && ov_rec->color_g == 100u && ov_rec->color_b == 50u);
        const auto c_live = bridge.get_color(ov_ni.node_handle);
        const auto op_live = bridge.get_opacity(ov_ni.node_handle);
        ARK_CHECK(c_live && c_live->r == 200u && c_live->g == 100u && c_live->b == 50u);
        ARK_CHECK(op_live && *op_live == 180u);

        // FIX-15: 2 consecutive EVENT_RENDERER_RECREATED with unchanged text & unchanged UV:
        //  - 0 re-rasterizations (total_text_rasterizations stays 1)
        //  - bitmap re-uploads on new generation (text_upload_count increments)
        //  - transient upload failure fails closed and retries cleanly on next frame!
        ARK_CHECK(post.total_text_rasterizations() == 1u);
        ARK_CHECK(post.inspect_handle(txt_ni.node_handle)->text_upload_count == 1u);

        bool fail_next_upload = false;
        uint64_t hook_upload_attempts = 0;
        post.set_text_upload_hook_for_test([&](uint64_t, const RichTextBitmap&) {
            ++hook_upload_attempts;
            if (fail_next_upload) {
                fail_next_upload = false;
                return false;
            }
            return true;
        });

        // Recreate #1 (healthy upload): re-uploads bitmap + replays uniforms with 0 re-rasterizations!
        const uint64_t replays_before = post.inspect_handle(ov_ni.node_handle)->uniform_replay_count;
        post.notify_renderer_recreated();
        ARK_CHECK(post.get_renderer_generation() == 2u);
        ARK_CHECK(post.total_text_rasterizations() == 1u);
        ARK_CHECK(post.inspect_handle(txt_ni.node_handle)->text_upload_count == 2u);
        ARK_CHECK(post.inspect_handle(txt_ni.node_handle)->text_upload_generation == 2u);
        ARK_CHECK(post.inspect_handle(ov_ni.node_handle)->uniform_replay_count > replays_before);
        ARK_CHECK(rt.update_frame(&g, false));
        ARK_CHECK(post.total_text_rasterizations() == 1u);

        // Recreate #2 (inject upload failure during recreate -> stays behind gen 3 -> next frame retries & succeeds!)
        fail_next_upload = true;
        post.notify_renderer_recreated();
        ARK_CHECK(post.get_renderer_generation() == 3u);
        ARK_CHECK(post.inspect_handle(txt_ni.node_handle)->text_upload_generation == 2u); // Failed closed!
        ARK_CHECK(rt.update_frame(&g, false)); // Retries cached bitmap upload without re-rasterizing!
        ARK_CHECK(post.total_text_rasterizations() == 1u);
        ARK_CHECK(post.inspect_handle(txt_ni.node_handle)->text_upload_generation == 3u);
        ARK_CHECK(post.inspect_handle(txt_ni.node_handle)->text_upload_count == 3u);

        // UV transform remained intact and was re-submitted past inner comparison!
        const auto uv_rec = post.inspect_handle(uv_ni.node_handle);
        ARK_CHECK(uv_rec && near_f(uv_rec->uv_transform[0], 0.25f) && near_f(uv_rec->uv_transform[3], 3.0f));

        // FIX-06-D compile failure fallback: inject compile failure -> downgrades to hardware blend & restores blend factors!
        rt.teardown();
        post.set_program_compile_hook_for_test([](std::string_view, std::string_view) { return false; });
        ARK_CHECK(rt.bind_graph(&g));
        ARK_CHECK(rt.attach_to_scene());
        ARK_CHECK(rt.inspect_node(0, ov_ni));
        ARK_CHECK(ov_ni.blend_plan.strategy == ScBlendStrategy::HonestDegradedHardware);
        ARK_CHECK(ov_ni.blend_plan.degraded);
        ARK_CHECK(!rt.diagnostics().empty());
        const auto fb_rec = post.inspect_handle(ov_ni.node_handle);
        ARK_CHECK(fb_rec && fb_rec->blend_src == 0x0302u && fb_rec->blend_dst == 0x0303u); // Restored from (ONE,ZERO)!
        ARK_CHECK(!fb_rec->grab_pass_enabled);

        rt.teardown();
        MockGlesState::s_cur = nullptr;
    }

    // --- 3. FIX-05: Depth-clip compile failure fail-closed + renderer recreate rebuild ---
    {
        GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, nullptr);
        NoteGroupRenderServiceConfig ncfg{};
        ncfg.isolator = &isolator;
        NoteGroupRenderService ngr(ncfg);
        ngr.set_bindings(std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline()));
        ngr.set_active_run_context(&fake_scene, 470u);

        // No backend -> capability absent
        ARK_CHECK((ngr.get_capabilities() & ARK_NOTE_GROUP_CAP_DEPTH_CLIP) == 0u);

        // Bind real backend with injected compile failure -> capability absent & set_note_depth_clip fails closed!
        post.set_depth_clip_compile_fail_for_test(true);
        NoteDepthClipBackend dc{};
        dc.ensure_program_state = [&](uint32_t mask, const float plane[4]) -> void* {
            return post.acquire_note_depth_clip_program_state(mask, plane);
        };
        dc.is_ready = [&]() -> bool { return post.is_note_depth_clip_ready(); };
        ngr.bind_depth_clip_backend(std::move(dc));
        post.set_depth_clip_renderer_recreated_callback([&]() { ngr.notify_depth_clip_renderer_recreated(); });

        uint64_t sid = 0;
        ARK_CHECK(ngr.begin_group_session(ctx, 2u, &sid) == ARK_NOTE_GROUP_OK);
        const float plane[4]{0.0f, 0.0f, 1.0f, -1500.0f};
        ARK_CHECK((ngr.get_capabilities() & ARK_NOTE_GROUP_CAP_DEPTH_CLIP) == 0u);
        ARK_CHECK(ngr.set_note_depth_clip(ctx, sid, ARK_NOTE_DEPTH_CLIP_ARC, plane) == ARK_NOTE_GROUP_UNAVAILABLE);

        // Recover compiler -> succeeds, compiles once, and automatically rebuilds on renderer recreate!
        post.set_depth_clip_compile_fail_for_test(false);
        ARK_CHECK((ngr.get_capabilities() & ARK_NOTE_GROUP_CAP_DEPTH_CLIP) != 0u);
        ARK_CHECK(ngr.set_note_depth_clip(ctx, sid, ARK_NOTE_DEPTH_CLIP_ARC | ARK_NOTE_DEPTH_CLIP_ENTRANCE_PLANE, plane) ==
                  ARK_NOTE_GROUP_OK);
        ARK_CHECK(post.inspect_depth_clip_state().compile_count == 1u);
        post.notify_renderer_recreated();
        ARK_CHECK(post.inspect_depth_clip_state().compile_count == 2u);
        ARK_CHECK(ngr.end_group_session(ctx, sid) == ARK_NOTE_GROUP_OK);
    }
}

void test_video_player_commands_and_drift() {
    struct Player {
        uintptr_t vt = 42;
        int plays = 0, pauses = 0, seeks = 0;
        float time = 0;
        alignas(void*) unsigned char pad[0x490 - 24]{};
        void* av = nullptr;
        float rate = 0;
    } player;
    static_assert(offsetof(Player, av) == 0x490);
    player.av = &player;
    bindings::VideoLayer api{};
    api.vtable = player.vt;
    api.play = [](void* p) { ++static_cast<Player*>(p)->plays; };
    api.pause = [](void* p) { ++static_cast<Player*>(p)->pauses; };
    api.seek = [](void* p, float t) { auto* v = static_cast<Player*>(p); ++v->seeks; v->time = t; };
    api.duration = [](void*) { return 10.0f; };
    api.current = [](void* p) { return static_cast<Player*>(p)->time; };
    bool sought = false;
    ARK_CHECK(api.sync(&player, 2500, 1.5f, false, false, true, false, false, true, sought));
    ARK_CHECK(player.plays == 1 && sought && player.time == 2.5f);
    ARK_CHECK(api.sync(&player, 2540, 1.5f, false, false, false, false, false, true, sought));
    ARK_CHECK(!sought && player.plays == 1);
    for (double t : {2000.0, 2200.0, 2350.0}) {
        ARK_CHECK(api.sync(&player, t, 1.0f, false, false, false, false, false, true, sought));
        ARK_CHECK(!sought && player.seeks == 1);
    }
    ARK_CHECK(api.sync(&player, 2900, 1.5f, false, false, false, false, false, true, sought));
    ARK_CHECK(sought && player.seeks == 2);
    api.set_rate = [](void* p, void*, float r) { static_cast<Player*>(p)->rate = r; };
    // Missing profile-driven AVPlayer offset must fail closed before mutating playback state.
    ARK_CHECK(!api.sync(&player, 500, 0.5f, true, true, false, false, true, true, sought));
    ARK_CHECK(player.pauses == 0 && !sought);
    api.avplayer_offset = 0x490;
    ARK_CHECK(api.sync(&player, 500, 0.5f, true, true, false, false, true, true, sought));
    ARK_CHECK(player.pauses == 1 && player.time == 0.5f && player.rate == 0);
    ARK_CHECK(api.sync(&player, 500, 0.5f, false, false, false, true, false, false, sought));
    ARK_CHECK(player.plays == 2 && player.rate == 0.5f);
    ARK_CHECK(api.sync(&player, 12000, 1.0f, false, true, false, false, true, false, sought));
    ARK_CHECK(player.time == 10 && player.rate == 1);
    player.vt = 99;
    ARK_CHECK(!api.sync(&player, 2000, 1, false, true, false, false, false, false, sought));
    ARK_CHECK(!sought && player.time == 10);
}

void test_p4_depth_clip_vert_no_double_mv_and_post_gl_load_diag() {
    using namespace ark::runtime;

    // 1. Arc body detachment regression: Cocos2d-x Sprite TrianglesCommand already transforms
    //    a_position into world space on CPU; kNoteDepthClipVertSrc MUST NOT double-multiply CC_MVMatrix!
    const std::string_view vsh = GraphicsPostService::note_depth_clip_vertex_source();
    ARK_CHECK(vsh.find("v_worldPos = a_position;") != std::string_view::npos);
    ARK_CHECK(vsh.find("gl_Position = CC_PMatrix * a_position;") != std::string_view::npos);
    ARK_CHECK(vsh.find("CC_MVMatrix") == std::string_view::npos);

    // 2. Post-FX Android GLES2 loader failure MUST log the exact missing symbol rather than failing silently.
    struct CapturingLogger final : core::ILogger {
        std::vector<std::string> errors;
        void log(ArkLogLevel level, std::string_view, std::string_view msg) override {
            if (level == ARK_LOG_ERROR) errors.emplace_back(msg);
        }
    } cap_log;

    auto ops_owned = std::make_unique<MockNodeOps>();
    auto* ops = ops_owned.get();
    CocosBridge bridge(std::move(ops_owned));
    P4TestOnlineSyncIsolator isolator;
    isolator.set_sandbox_mode(ARK_SANDBOX_OFFLINE);
    int fake_scene = 91;
    isolator.begin_gameplay_session("test_p4_gl_diag", &fake_scene);
    isolator.bind_result_run(&fake_scene, 910u, 91u, 2, 1u);
    const ArkNodeHandle scene_h = bridge.wrap_borrowed_node(ops->alloc_node("GameScene"), &fake_scene);

    GraphicsPostService post(&bridge, nullptr, &isolator, nullptr, &cap_log);
    post.set_gl_proc_loader([](const char* name) -> void* {
        if (name && std::strcmp(name, "glCreateShader") == 0) return nullptr;
        return MockGlesState::proc_loader(name);
    });
    P4DummyModCtx dummy{};
    const auto* ctx = reinterpret_cast<const ArkModContext*>(&dummy);
    uint32_t sup = 0;
    uint64_t pid = 0;
    ARK_CHECK(post.post_attach(ctx, scene_h, 0, ARK_POST_EFFECT_BLOOM, &sup, &pid) == ARK_GRAPHICS_POST_OK);
    ArkPostProcessState st{};
    st.struct_size = static_cast<uint32_t>(sizeof(st));
    st.active_mask = ARK_POST_EFFECT_BLOOM;
    ARK_CHECK(post.post_update(ctx, pid, &st, true) == ARK_GRAPHICS_POST_OK);
    ARK_CHECK(!post.execute_post_pass(pid, nullptr));
    ARK_CHECK(!cap_log.errors.empty());
    ARK_CHECK(cap_log.errors.front().find("glCreateShader") != std::string::npos);
    ARK_CHECK(post.post_release(ctx, pid) == ARK_GRAPHICS_POST_OK);
}

void test_p4_video_fit_bfs_dirty_vp_and_camera_mask() {
    using namespace ark::runtime;

    const auto bindings_ptr = std::make_shared<bindings::ResolvedBindings>(bindings::ResolvedBindings::baseline());
    const auto& b = *bindings_ptr;

    struct RawNode {
        alignas(16) std::array<uint8_t, 0x600> bytes{};
        void* ptr() noexcept { return bytes.data(); }
    };

    // Fake Itanium RTTI vtable for N7cocos2d6CameraE (vt[-1] -> {0, type_name})
    static const char kCameraTypeName[] = "N7cocos2d6CameraE";
    static const uintptr_t kCameraTypeInfo[2] = {0u, reinterpret_cast<uintptr_t>(kCameraTypeName)};
    static void* kCameraVtableStorage[4] = {
        const_cast<uintptr_t*>(kCameraTypeInfo), nullptr, nullptr, nullptr
    };
    static void** const kCameraVtable = kCameraVtableStorage + 1;

    // Fake vtable for BackgroundLayer returning identity from get_node_to_world_transform_slot
    static std::array<void*, 160> bg_vtable_storage{};
    void** bg_vtable = bg_vtable_storage.data() + 1;
    bg_vtable[-1] = nullptr;
    bg_vtable[b.cocos_node.get_node_to_world_transform_slot] = reinterpret_cast<void*>(
        +[](void*) -> bindings::RawMat4 {
            bindings::RawMat4 id{};
            id.values = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
            return id;
        });

    auto ops_owned = std::make_unique<MockNodeOps>();
    auto* ops = ops_owned.get();

    RawNode scene_buf, track_buf, bg_buf, cam_buf;
    std::vector<RawNode> dummy_notes(2500); // Depth-2 under TrackLayer before Camera: LIFO DFS would starve!
    MockNode* video_node = ops->alloc_node("video");
    video_node->size = {1920.0f, 1080.0f};
    video_node->camera_mask = 0x0008u;

    ops->add_child(scene_buf.ptr(), track_buf.ptr(), 0);
    for (auto& dn : dummy_notes) ops->add_child(track_buf.ptr(), dn.ptr(), 0);
    ops->add_child(scene_buf.ptr(), bg_buf.ptr(), 1);
    ops->add_child(scene_buf.ptr(), cam_buf.ptr(), 2);
    ops->add_child(bg_buf.ptr(), video_node, 0);

    bindings::CocosNodeView(bg_buf.ptr(), b).set_vtable_ptr(reinterpret_cast<uintptr_t>(bg_vtable));

    // Configure Camera: camera_flag=0x0008, view_projection_dirty=1 (cached VP all zeros!), valid P & V
    const bindings::CocosCameraView cv(cam_buf.ptr(), b);
    cv.set_vtable_ptr(reinterpret_cast<uintptr_t>(kCameraVtable));
    bindings::detail::write_mem<uint16_t>(cam_buf.ptr(), b.camera.camera_flag_offset, 0x0008u);
    cv.set_view_projection_dirty(1u);
    bindings::RawMat4 proj{};
    proj.values = {
        2.0f / 1280.0f, 0.0f,          0.0f, 0.0f,
        0.0f,           2.0f / 720.0f, 0.0f, 0.0f,
        0.0f,           0.0f,         -1.0f, 0.0f,
        0.0f,           0.0f,          0.0f, 1.0f,
    };
    bindings::RawMat4 view{};
    view.values = {
        1.0f,    0.0f,    0.0f, 0.0f,
        0.0f,    1.0f,    0.0f, 0.0f,
        0.0f,    0.0f,    1.0f, 0.0f,
        -640.0f, -360.0f, 0.0f, 1.0f,
    };
    bindings::RawMat4 zero_vp{};
    cv.set_projection_mat4(proj);
    bindings::detail::write_mem<bindings::RawMat4>(cam_buf.ptr(), b.camera.view_mat4_offset, view);
    bindings::detail::write_mem<bindings::RawMat4>(cam_buf.ptr(), b.camera.view_projection_mat4_offset, zero_vp);

    CocosBridge bridge(std::move(ops_owned));
    GameplayContext gctx(&bridge);
    gctx.attach_game_scene(scene_buf.ptr(), "test_vbg_bfs", 2);
    const ArkNodeHandle bg_h = bridge.wrap_borrowed_node(bg_buf.ptr(), scene_buf.ptr());
    const ArkNodeHandle vh = bridge.wrap_borrowed_node(video_node, scene_buf.ptr());

    GraphicsMediaService media(&bridge, &gctx, nullptr);
    media.set_bindings(bindings_ptr);

    float fx = 0.0f, fy = 0.0f, fs = 0.0f;
    ARK_CHECK(media.compute_video_fit_for_test(vh, bg_h, fx, fy, fs));
    ARK_CHECK(near_f(fx, 640.0f, 1e-1f));
    ARK_CHECK(near_f(fy, 360.0f, 1e-1f));
    ARK_CHECK(near_f(fs, 1280.0f / 1920.0f, 1e-3f));
}

ARK_REGISTER_TEST(scenecontrol_p4, test_p4_video_fit_bfs_dirty_vp_and_camera_mask);
ARK_REGISTER_TEST(scenecontrol_p4, test_p4_depth_clip_vert_no_double_mv_and_post_gl_load_diag);
ARK_REGISTER_TEST(scenecontrol_p4, test_video_player_commands_and_drift);
ARK_REGISTER_TEST(scenecontrol_p4, test_p4_post_lua_controllers);
ARK_REGISTER_TEST(scenecontrol_p4, test_p4_1_post_process_7_plus_2_gl_state_bypass_and_recreate);
ARK_REGISTER_TEST(scenecontrol_p4, test_p4_2_fmod_fft_smoothing_on_demand_dsp_and_10x_switch_zero_leak);
ARK_REGISTER_TEST(scenecontrol_p4, test_p4_3_video_background_sync_tint_cleanup_and_entrance_clip);
ARK_REGISTER_TEST(scenecontrol_p4, test_p4_3_legacy_specialscene_v1_rewind_and_cleanup);
ARK_REGISTER_TEST(scenecontrol_p4, test_p4_offline_isolation_gates_and_c11_cpp20_consumers);
ARK_REGISTER_TEST(scenecontrol_p4, test_p4_120hz_zero_alloc_hot_path_1000_frames);
ARK_REGISTER_TEST(scenecontrol_p4, test_p4_merged_fixes_render_clip_blend_color_and_recreate);

} // namespace ark::tests
