#include "graphics_service/graphics_post_service.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "ark/core/shadow_vtable_manager.hpp"
#include "ark/core/signature_resolver.hpp"
#include "ark_note_group_render_api.h"
#include "cocos312/game_string.hpp"
#include "cocos312/node_abi.hpp"
#include "game/targets.hpp"
#include "gameplay_service/gameplay_port.hpp"
#include "host/generated/ark_graphics_post_api.generated.hpp"
#include "sandbox_service/isolation_port.hpp"
#include "ui_service/ui_bridge_port.hpp"

namespace ark::runtime {

namespace {

struct GraphicsPostGlobals {
    std::atomic<GraphicsPostService*> c_abi_owner{nullptr};
};

GraphicsPostGlobals& graphics_post_globals() {
    static GraphicsPostGlobals g;
    return g;
}

constexpr uint32_t kGlNearest = 0x2600u;
constexpr uint32_t kGlLinear = 0x2601u;
constexpr uint32_t kGlRepeat = 0x2901u;
constexpr uint32_t kGlClampToEdge = 0x812Fu;
constexpr int32_t kCocosPixelFormatRgba8888 = 2;
constexpr size_t kMaxManagedNodesPerService = 4096u;
constexpr size_t kMaxCustomPrograms = 512u;
constexpr uint32_t kMaxRasterBitmapDim = 2048u;
constexpr uint32_t kBloomLevels = 6u;
constexpr int32_t kMaxPostViewportDim = 8192;

// Portable GLES 2.0 constants (zero platform GL headers required in runtime/).
constexpr uint32_t kGlFalse = 0u;
constexpr uint32_t kGlTrue = 1u;
constexpr uint32_t kGlTriangleStrip = 0x0005u;
constexpr uint32_t kGlUnsignedByte = 0x1401u;
constexpr uint32_t kGlFloat = 0x1406u;
constexpr uint32_t kGlRgba = 0x1908u;
constexpr uint32_t kGlTexture2D = 0x0DE1u;
constexpr uint32_t kGlTextureMagFilter = 0x2800u;
constexpr uint32_t kGlTextureMinFilter = 0x2801u;
constexpr uint32_t kGlTextureWrapS = 0x2802u;
constexpr uint32_t kGlTextureWrapT = 0x2803u;
constexpr uint32_t kGlTexture0 = 0x84C0u;
constexpr uint32_t kGlTexture1 = 0x84C1u;
constexpr uint32_t kGlArrayBuffer = 0x8892u;
constexpr uint32_t kGlStaticDraw = 0x88E4u;
constexpr uint32_t kGlFragmentShader = 0x8B30u;
constexpr uint32_t kGlVertexShader = 0x8B31u;
constexpr uint32_t kGlCompileStatus = 0x8B81u;
constexpr uint32_t kGlLinkStatus = 0x8B82u;
constexpr uint32_t kGlFramebuffer = 0x8D40u;
constexpr uint32_t kGlColorAttachment0 = 0x8CE0u;
constexpr uint32_t kGlFramebufferComplete = 0x8CD5u;
constexpr uint32_t kGlFramebufferBinding = 0x8CA6u;
constexpr uint32_t kGlViewport = 0x0BA2u;
constexpr uint32_t kGlCurrentProgram = 0x8B8Du;
constexpr uint32_t kGlActiveTexture = 0x84E0u;
constexpr uint32_t kGlTextureBinding2D = 0x8069u;
constexpr uint32_t kGlArrayBufferBinding = 0x8894u;
constexpr uint32_t kGlColorWritemask = 0x0C23u;
constexpr uint32_t kGlBlend = 0x0BE2u;
constexpr uint32_t kGlScissorTest = 0x0C11u;
constexpr uint32_t kGlDepthTest = 0x0B71u;
constexpr uint32_t kGlCullFace = 0x0B44u;
constexpr uint32_t kGlVertexAttribArrayEnabled = 0x8622u;
constexpr uint32_t kGlAttribSize = 0x8623u;
constexpr uint32_t kGlAttribStride = 0x8624u;
constexpr uint32_t kGlAttribType = 0x8625u;
constexpr uint32_t kGlAttribNormalized = 0x886Au;
constexpr uint32_t kGlAttribBuffer = 0x889Fu;
constexpr uint32_t kGlAttribPointer = 0x8645u;
constexpr uint32_t kGlFuncAdd = 0x8006u;
constexpr uint32_t kGlBlendEquationRgb = 0x8009u;
constexpr uint32_t kGlVersion = 0x1F02u;
constexpr uint32_t kGlExtensions = 0x1F03u;
constexpr uint32_t kGlVertexArrayBinding = 0x85B5u;

[[nodiscard]] bool has_gl_extension_token(std::string_view extensions, std::string_view needle) noexcept {
    if (extensions.empty() || needle.empty()) return false;
    size_t pos = 0;
    while (pos < extensions.size()) {
        while (pos < extensions.size() && extensions[pos] == ' ') ++pos;
        if (pos >= extensions.size()) break;
        const size_t end = extensions.find(' ', pos);
        const std::string_view tok = (end == std::string_view::npos)
                                         ? extensions.substr(pos)
                                         : extensions.substr(pos, end - pos);
        if (tok == needle) return true;
        if (end == std::string_view::npos) break;
        pos = end + 1;
    }
    return false;
}

constexpr const char* kNoteDepthClipVertSrc =
    "attribute vec4 a_position;\n"
    "attribute vec2 a_texCoord;\n"
    "attribute vec4 a_color;\n"
    "#ifdef GL_ES\n"
    "varying lowp vec4 v_fragmentColor;\n"
    "varying mediump vec2 v_texCoord;\n"
    "varying highp vec4 v_worldPos;\n"
    "#else\n"
    "varying vec4 v_fragmentColor;\n"
    "varying vec2 v_texCoord;\n"
    "varying vec4 v_worldPos;\n"
    "#endif\n"
    "void main() {\n"
    "    v_worldPos = a_position;\n"
    "    gl_Position = CC_PMatrix * a_position;\n"
    "    v_fragmentColor = a_color;\n"
    "    v_texCoord = a_texCoord;\n"
    "}\n";

constexpr const char* kNoteDepthClipFragSrc =
    "#ifdef GL_ES\n"
    "precision highp float;\n"
    "#endif\n"
    "varying vec4 v_fragmentColor;\n"
    "varying vec2 v_texCoord;\n"
    "varying vec4 v_worldPos;\n"
    "uniform vec4 u_arkClipPlane;\n"
    "uniform float u_arkClipEnabled;\n"
    "void main() {\n"
    "    if (u_arkClipEnabled > 0.5 && dot(vec4(v_worldPos.xyz, 1.0), u_arkClipPlane) < 0.0) {\n"
    "        discard;\n"
    "    }\n"
    "    gl_FragColor = v_fragmentColor * texture2D(CC_Texture0, v_texCoord);\n"
    "}\n";

using GlEnum = uint32_t;
using GlUint = uint32_t;
using GlInt = int32_t;
using GlSizei = int32_t;
using GlBoolean = uint8_t;
using GlSizeiptr = ptrdiff_t;

struct Gles2Dispatch {
    void (*GetIntegerv)(GlEnum pname, GlInt* data) = nullptr;
    void (*GetBooleanv)(GlEnum pname, GlBoolean* data) = nullptr;
    void (*GetVertexAttribPointerv)(GlUint, GlEnum, void**) = nullptr;
    void (*GetVertexAttribiv)(GlUint index, GlEnum pname, GlInt* params) = nullptr;
    GlBoolean (*IsEnabled)(GlEnum cap) = nullptr;
    void (*Enable)(GlEnum cap) = nullptr;
    void (*Disable)(GlEnum cap) = nullptr;
    void (*ColorMask)(GlBoolean r, GlBoolean g, GlBoolean b, GlBoolean a) = nullptr;
    void (*Viewport)(GlInt x, GlInt y, GlSizei w, GlSizei h) = nullptr;
    GlUint (*CreateShader)(GlEnum type) = nullptr;
    void (*ShaderSource)(GlUint shader, GlSizei count, const char* const* str, const GlInt* length) = nullptr;
    void (*CompileShader)(GlUint shader) = nullptr;
    void (*GetShaderiv)(GlUint shader, GlEnum pname, GlInt* params) = nullptr;
    void (*DeleteShader)(GlUint shader) = nullptr;
    GlUint (*CreateProgram)() = nullptr;
    void (*AttachShader)(GlUint prog, GlUint shader) = nullptr;
    void (*LinkProgram)(GlUint prog) = nullptr;
    void (*GetProgramiv)(GlUint prog, GlEnum pname, GlInt* params) = nullptr;
    void (*DeleteProgram)(GlUint prog) = nullptr;
    void (*UseProgram)(GlUint prog) = nullptr;
    GlInt (*GetUniformLocation)(GlUint prog, const char* name) = nullptr;
    GlInt (*GetAttribLocation)(GlUint prog, const char* name) = nullptr;
    void (*Uniform1i)(GlInt loc, GlInt v0) = nullptr;
    void (*Uniform1f)(GlInt loc, float v0) = nullptr;
    void (*Uniform2f)(GlInt loc, float v0, float v1) = nullptr;
    void (*Uniform4fv)(GlInt loc, GlSizei count, const float* val) = nullptr;
    void (*GenBuffers)(GlSizei n, GlUint* bufs) = nullptr;
    void (*DeleteBuffers)(GlSizei n, const GlUint* bufs) = nullptr;
    void (*BindBuffer)(GlEnum target, GlUint buf) = nullptr;
    void (*BufferData)(GlEnum target, GlSizeiptr size, const void* data, GlEnum usage) = nullptr;
    void (*EnableVertexAttribArray)(GlUint index) = nullptr;
    void (*DisableVertexAttribArray)(GlUint index) = nullptr;
    void (*VertexAttribPointer)(GlUint index, GlInt size, GlEnum type, GlBoolean normalized,
                                GlSizei stride, const void* pointer) = nullptr;
    void (*GenTextures)(GlSizei n, GlUint* textures) = nullptr;
    void (*DeleteTextures)(GlSizei n, const GlUint* textures) = nullptr;
    void (*ActiveTexture)(GlEnum texture) = nullptr;
    void (*BindTexture)(GlEnum target, GlUint texture) = nullptr;
    void (*TexParameteri)(GlEnum target, GlEnum pname, GlInt param) = nullptr;
    void (*TexImage2D)(GlEnum target, GlInt level, GlInt internalformat, GlSizei w, GlSizei h,
                       GlInt border, GlEnum format, GlEnum type, const void* pixels) = nullptr;
    void (*CopyTexSubImage2D)(GlEnum target, GlInt level, GlInt xoff, GlInt yoff,
                              GlInt x, GlInt y, GlSizei w, GlSizei h) = nullptr;
    void (*GenFramebuffers)(GlSizei n, GlUint* fbs) = nullptr;
    void (*DeleteFramebuffers)(GlSizei n, const GlUint* fbs) = nullptr;
    void (*BindFramebuffer)(GlEnum target, GlUint fb) = nullptr;
    void (*FramebufferTexture2D)(GlEnum target, GlEnum attachment, GlEnum textarget,
                                 GlUint texture, GlInt level) = nullptr;
    GlEnum (*CheckFramebufferStatus)(GlEnum target) = nullptr;
    void (*DrawArrays)(GlEnum mode, GlInt first, GlSizei count) = nullptr;
    const unsigned char* (*GetString)(GlEnum name) = nullptr;
    void (*BlendEquation)(GlEnum mode) = nullptr;
    void (*GetShaderInfoLog)(GlUint shader, GlSizei maxLen, GlSizei* length, char* infoLog) = nullptr;
    void (*GetProgramInfoLog)(GlUint prog, GlSizei maxLen, GlSizei* length, char* infoLog) = nullptr;
    void (*BindVertexArray)(GlUint array) = nullptr;
    void (*BlitFramebuffer)(GlInt, GlInt, GlInt, GlInt, GlInt, GlInt, GlInt, GlInt, GlUint, GlEnum) = nullptr;

    [[nodiscard]] bool load(const GlProcLoaderFn& loader, const char** out_missing = nullptr) noexcept {
        if (!loader) {
            if (out_missing) *out_missing = "<null loader>";
            return false;
        }
        auto req = [&](auto& fn, const char* name) -> bool {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(loader(name));
            if (!fn && out_missing && !*out_missing) *out_missing = name;
            return fn != nullptr;
        };
        auto opt = [&](auto& fn, const char* name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(loader(name));
        };
        bool ok = true;
        ok = ok && req(GetIntegerv, "glGetIntegerv");
        ok = ok && req(GetBooleanv, "glGetBooleanv");
        ok = ok && req(GetVertexAttribiv, "glGetVertexAttribiv");
        ok = ok && req(GetVertexAttribPointerv, "glGetVertexAttribPointerv");
        ok = ok && req(IsEnabled, "glIsEnabled");
        ok = ok && req(Enable, "glEnable");
        ok = ok && req(Disable, "glDisable");
        ok = ok && req(ColorMask, "glColorMask");
        ok = ok && req(Viewport, "glViewport");
        ok = ok && req(CreateShader, "glCreateShader");
        ok = ok && req(ShaderSource, "glShaderSource");
        ok = ok && req(CompileShader, "glCompileShader");
        ok = ok && req(GetShaderiv, "glGetShaderiv");
        ok = ok && req(DeleteShader, "glDeleteShader");
        ok = ok && req(CreateProgram, "glCreateProgram");
        ok = ok && req(AttachShader, "glAttachShader");
        ok = ok && req(LinkProgram, "glLinkProgram");
        ok = ok && req(GetProgramiv, "glGetProgramiv");
        ok = ok && req(DeleteProgram, "glDeleteProgram");
        ok = ok && req(UseProgram, "glUseProgram");
        ok = ok && req(GetUniformLocation, "glGetUniformLocation");
        ok = ok && req(GetAttribLocation, "glGetAttribLocation");
        ok = ok && req(Uniform1i, "glUniform1i");
        ok = ok && req(Uniform1f, "glUniform1f");
        ok = ok && req(Uniform2f, "glUniform2f");
        ok = ok && req(Uniform4fv, "glUniform4fv");
        ok = ok && req(GenBuffers, "glGenBuffers");
        ok = ok && req(DeleteBuffers, "glDeleteBuffers");
        ok = ok && req(BindBuffer, "glBindBuffer");
        ok = ok && req(BufferData, "glBufferData");
        ok = ok && req(EnableVertexAttribArray, "glEnableVertexAttribArray");
        ok = ok && req(DisableVertexAttribArray, "glDisableVertexAttribArray");
        ok = ok && req(VertexAttribPointer, "glVertexAttribPointer");
        ok = ok && req(GenTextures, "glGenTextures");
        ok = ok && req(DeleteTextures, "glDeleteTextures");
        ok = ok && req(ActiveTexture, "glActiveTexture");
        ok = ok && req(BindTexture, "glBindTexture");
        ok = ok && req(TexParameteri, "glTexParameteri");
        ok = ok && req(TexImage2D, "glTexImage2D");
        ok = ok && req(CopyTexSubImage2D, "glCopyTexSubImage2D");
        ok = ok && req(GenFramebuffers, "glGenFramebuffers");
        ok = ok && req(DeleteFramebuffers, "glDeleteFramebuffers");
        ok = ok && req(BindFramebuffer, "glBindFramebuffer");
        ok = ok && req(FramebufferTexture2D, "glFramebufferTexture2D");
        ok = ok && req(CheckFramebufferStatus, "glCheckFramebufferStatus");
        ok = ok && req(DrawArrays, "glDrawArrays");
        opt(GetString, "glGetString");
        opt(BlitFramebuffer, "glBlitFramebuffer");
        opt(BlendEquation, "glBlendEquation");
        opt(GetShaderInfoLog, "glGetShaderInfoLog");
        opt(GetProgramInfoLog, "glGetProgramInfoLog");
        opt(BindVertexArray, "glBindVertexArray");
        if (!BindVertexArray) opt(BindVertexArray, "glBindVertexArrayOES");
        return ok;
    }
};

constexpr const char* kPostQuadVertSrc =
    "attribute vec2 a_position;\n"
    "attribute vec2 a_texCoord;\n"
    "varying vec2 v_uv;\n"
    "void main() {\n"
    "    v_uv = a_texCoord;\n"
    "    gl_Position = vec4(a_position, 0.0, 1.0);\n"
    "}\n";

constexpr const char* kPostBloomFragSrc =
    "#ifdef GL_ES\n"
    "precision highp float;\n"
    "#endif\n"
    "varying vec2 v_uv;\n"
    "uniform sampler2D u_srcTex;\n"
    "uniform sampler2D u_lrgTex;\n"
    "uniform vec4 u_thresh;\n"
    "uniform vec4 u_params;\n"
    "uniform vec2 u_srcSize;\n"
    "uniform int u_mode;\n"
    "vec3 toLin(vec3 c) {\n"
    "    vec3 hi = pow(max(vec3(0.0), (c + 0.055) / 1.055), vec3(2.4));\n"
    "    return mix(hi, c / 12.92, step(c, vec3(0.04045)));\n"
    "}\n"
    "vec4 sampleTap(sampler2D t, vec2 p, vec2 sz) {\n"
    "    vec2 px = clamp(p * sz, vec2(0.5), sz - 0.5);\n"
    "    return texture2D(t, px / sz);\n"
    "}\n"
    "void main() {\n"
    "    vec2 tx = 1.0 / max(u_srcSize, vec2(1.0));\n"
    "    if (u_mode == 2) {\n"
    "        vec2 s = tx * u_params.z;\n"
    "        vec4 up = (sampleTap(u_srcTex, v_uv + vec2(-s.x, -s.y), u_srcSize) +\n"
    "                   sampleTap(u_srcTex, v_uv + vec2( s.x, -s.y), u_srcSize) +\n"
    "                   sampleTap(u_srcTex, v_uv + vec2(-s.x,  s.y), u_srcSize) +\n"
    "                   sampleTap(u_srcTex, v_uv + vec2( s.x,  s.y), u_srcSize)) * 0.125 +\n"
    "                  (sampleTap(u_srcTex, v_uv + vec2(-s.x,  0.0), u_srcSize) +\n"
    "                   sampleTap(u_srcTex, v_uv + vec2( s.x,  0.0), u_srcSize) +\n"
    "                   sampleTap(u_srcTex, v_uv + vec2( 0.0, -s.y), u_srcSize) +\n"
    "                   sampleTap(u_srcTex, v_uv + vec2( 0.0,  s.y), u_srcSize)) * 0.125;\n"
    "        gl_FragColor = texture2D(u_lrgTex, v_uv) + up;\n"
    "        return;\n"
    "    }\n"
    "    vec4 c = (sampleTap(u_srcTex, v_uv + tx * vec2(-0.5, -0.5), u_srcSize) +\n"
    "              sampleTap(u_srcTex, v_uv + tx * vec2( 0.5, -0.5), u_srcSize) +\n"
    "              sampleTap(u_srcTex, v_uv + tx * vec2(-0.5,  0.5), u_srcSize) +\n"
    "              sampleTap(u_srcTex, v_uv + tx * vec2( 0.5,  0.5), u_srcSize)) * 0.25;\n"
    "    if (u_mode == 0) {\n"
    "        c.rgb = min(toLin(c.rgb) * u_params.w, vec3(u_params.x));\n"
    "        float br = max(c.r, max(c.g, c.b));\n"
    "        float soft = clamp(br - u_thresh.y, 0.0, u_thresh.z);\n"
    "        soft = soft * soft * u_thresh.w;\n"
    "        float contrib = max(soft, br - u_thresh.x) / max(br, 1e-4);\n"
    "        c.rgb *= contrib;\n"
    "    }\n"
    "    gl_FragColor = vec4(c.rgb, 1.0);\n"
    "}\n";

constexpr const char* kPostCompositeFragSrc =
    "#ifdef GL_ES\n"
    "precision highp float;\n"
    "#endif\n"
    "varying vec2 v_uv;\n"
    "uniform sampler2D u_sceneTex;\n"
    "uniform sampler2D u_bloomTex;\n"
    "uniform int u_effects;\n"
    "uniform vec4 u_lens[2];\n"
    "uniform vec4 u_vignette[3];\n"
    "uniform vec4 u_chroma;\n"
    "uniform vec4 u_grain;\n"
    "uniform float u_grainInt;\n"
    "uniform vec4 u_bloom;\n"
    "uniform vec4 u_grade[9];\n"
    "uniform vec4 u_viewport;\n"
    "uniform vec2 u_sceneSize;\n"
    "uniform vec2 u_bloomSize;\n"
    "uniform float u_exposure;\n"
    "const vec3 kLuma = vec3(0.2126729, 0.7151522, 0.0721750);\n"
    "bool hasBit(int bit) { return floor(mod(float(u_effects) / float(bit), 2.0)) >= 1.0; }\n"
    "vec3 toLin(vec3 c) {\n"
    "    vec3 hi = pow(max(vec3(0.0), (c + 0.055) / 1.055), vec3(2.4));\n"
    "    return mix(hi, c / 12.92, step(c, vec3(0.04045)));\n"
    "}\n"
    "vec3 toGam(vec3 c) {\n"
    "    vec3 hi = 1.055 * pow(max(c, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055;\n"
    "    return mix(hi, c * 12.92, step(c, vec3(0.0031308)));\n"
    "}\n"
    "vec2 distort(vec2 p) {\n"
    "    if (!hasBit(64)) return p;\n"
    "    p = 0.5 + (p - 0.5) * u_lens[1].z;\n"
    "    vec2 d = (p - 0.5 - u_lens[0].xy) * u_lens[0].zw;\n"
    "    float r = length(d);\n"
    "    if (r < 1e-6) return p;\n"
    "    float m = u_lens[1].w > 0.0 ? tan(r * u_lens[1].x) / u_lens[1].y : atan(r * u_lens[1].y) * u_lens[1].x;\n"
    "    return p + d * (m / r - 1.0);\n"
    "}\n"
    "vec4 sampleScene(vec2 p) {\n"
    "    vec2 px = clamp(p * u_sceneSize, vec2(0.5), u_sceneSize - 0.5);\n"
    "    return texture2D(u_sceneTex, px / u_sceneSize);\n"
    "}\n"
    "vec4 sampleChroma(vec2 p) {\n"
    "    if (!hasBit(4)) return sampleScene(p);\n"
    "    vec2 scr = 2.0 * v_uv - 1.0;\n"
    "    vec2 dist = -scr * dot(scr, scr) * u_chroma.x;\n"
    "    int cnt = u_chroma.y != 0.0 ? 3 : int(clamp(length(dist * u_viewport.xy * 0.5), 3.0, 12.0));\n"
    "    vec4 col = vec4(0.0), norm = vec4(0.0);\n"
    "    for (int i = 0; i < 12; ++i) {\n"
    "        if (i >= cnt) break;\n"
    "        float fi = float(i) / float(cnt);\n"
    "        float rgb = clamp(3.0 * (fi + 0.5 / float(cnt)) - 0.5, 0.0, 2.0);\n"
    "        vec4 sp = vec4(max(vec3(0.0), 1.0 - abs(rgb - vec3(0.0, 1.0, 2.0))), 1.0);\n"
    "        col += sampleScene(distort(v_uv + fi * dist)) * sp;\n"
    "        norm += sp;\n"
    "    }\n"
    "    return col / max(norm, vec4(1e-4));\n"
    "}\n"
    "vec3 rgbToHsv(vec3 c) {\n"
    "    vec4 K = vec4(0.0, -1.0/3.0, 2.0/3.0, -1.0);\n"
    "    vec4 p = mix(vec4(c.bg, K.wz), vec4(c.gb, K.xy), step(c.b, c.g));\n"
    "    vec4 q = mix(vec4(p.xyw, c.r), vec4(c.r, p.yzx), step(p.x, c.r));\n"
    "    float d = q.x - min(q.w, q.y);\n"
    "    return vec3(abs(q.z + (q.w - q.y) / (6.0 * d + 1e-6)), d / (q.x + 1e-6), q.x);\n"
    "}\n"
    "vec3 hsvToRgb(vec3 c) {\n"
    "    vec3 p = abs(fract(c.xxx + vec3(1.0, 2.0/3.0, 1.0/3.0)) * 6.0 - 3.0);\n"
    "    return c.z * mix(vec3(1.0), clamp(p - 1.0, 0.0, 1.0), c.y);\n"
    "}\n"
    "vec3 applyGrade(vec3 c) {\n"
    "    mat3 toLMS = mat3(0.3904054, 0.0708416, 0.0231082, 0.5499412, 0.9631718, 0.1280214, 0.0089263, 0.0013577, 0.9362454);\n"
    "    mat3 toRGB = mat3(2.85847, -0.210182, -0.041812, -1.61459, 1.15841, -0.118169, -0.01386, 0.00047, 1.06867);\n"
    "    c *= max(u_grade[8].w, 0.0);\n"
    "    c = max(toRGB * ((toLMS * c) * u_grade[0].rgb), vec3(0.0));\n"
    "    c *= u_grade[1].rgb;\n"
    "    c = max(vec3(dot(c, u_grade[2].rgb), dot(c, u_grade[3].rgb), dot(c, u_grade[4].rgb)), vec3(0.0));\n"
    "    c = max(c * u_grade[7].rgb + u_grade[5].rgb, vec3(0.0));\n"
    "    c = pow(c, u_grade[6].rgb);\n"
    "    c = max((c - 0.18) * u_grade[8].z + 0.18, vec3(0.0));\n"
    "    vec3 hsv = rgbToHsv(c);\n"
    "    hsv.x = fract(hsv.x + u_grade[8].x);\n"
    "    hsv.y = clamp(hsv.y * u_grade[8].y, 0.0, 1.0);\n"
    "    return hsvToRgb(hsv);\n"
    "}\n"
    "void main() {\n"
    "    vec2 d = distort(v_uv);\n"
    "    vec4 c = sampleChroma(d);\n"
    "    c.rgb = toLin(c.rgb) * (hasBit(1) ? u_exposure : 1.0);\n"
    "    if (hasBit(2)) {\n"
    "        vec2 bs = clamp(d * u_bloomSize, vec2(0.5), u_bloomSize - 0.5) / u_bloomSize;\n"
    "        c.rgb += texture2D(u_bloomTex, bs).rgb * u_bloom.rgb * u_bloom.a;\n"
    "    }\n"
    "    if (hasBit(256)) {\n"
    "        vec2 edge = abs(d - u_vignette[1].xy) * u_vignette[1].z;\n"
    "        edge.x *= mix(1.0, u_viewport.x / max(u_viewport.y, 1.0), u_vignette[2].y);\n"
    "        edge = pow(clamp(edge, 0.0, 1.0), vec2(u_vignette[2].x));\n"
    "        float w = pow(clamp(1.0 - dot(edge, edge), 0.0, 1.0), u_vignette[1].w);\n"
    "        c = vec4(c.rgb * mix(u_vignette[0].rgb, vec3(1.0), w), mix(1.0, c.a, w));\n"
    "    }\n"
    "    if (hasBit(32)) {\n"
    "        float resp = mix(1.0, 1.0 - sqrt(clamp(dot(clamp(c.rgb, 0.0, 1.0), kLuma), 0.0, 1.0)), u_grain.z);\n"
    "        vec2 gp = floor(v_uv * u_viewport.xy * u_grain.w) + u_grain.xy;\n"
    "        float n = fract(sin(dot(gp, vec2(12.9898, 78.233))) * 43758.5453) * 2.0 - 1.0;\n"
    "        c.rgb += c.rgb * (n * u_grainInt * resp * 0.05);\n"
    "    }\n"
    "    if (hasBit(8)) c.rgb = applyGrade(c.rgb);\n"
    "    gl_FragColor = vec4(toGam(max(c.rgb, vec3(0.0))), c.a);\n"
    "}\n";

GlUint compile_gl_shader(const Gles2Dispatch& gl,
                         GlEnum type,
                         const char* src,
                         char* err_buf = nullptr,
                         size_t err_cap = 0) noexcept {
    const GlUint s = gl.CreateShader(type);
    if (!s) return 0;
    gl.ShaderSource(s, 1, &src, nullptr);
    gl.CompileShader(s);
    GlInt ok = 0;
    gl.GetShaderiv(s, kGlCompileStatus, &ok);
    if (!ok) {
        if (err_buf && err_cap > 1u && gl.GetShaderInfoLog) {
            GlSizei len = 0;
            gl.GetShaderInfoLog(s, static_cast<GlSizei>(err_cap - 1u), &len, err_buf);
            err_buf[std::min<size_t>(static_cast<size_t>(std::max<GlSizei>(len, 0)), err_cap - 1u)] = '\0';
        }
        gl.DeleteShader(s);
        return 0;
    }
    return s;
}

GlUint link_gl_program(const Gles2Dispatch& gl,
                       const char* vert,
                       const char* frag,
                       char* err_buf = nullptr,
                       size_t err_cap = 0) noexcept {
    const GlUint vs = compile_gl_shader(gl, kGlVertexShader, vert, err_buf, err_cap);
    if (!vs) return 0;
    const GlUint fs = compile_gl_shader(gl, kGlFragmentShader, frag, err_buf, err_cap);
    if (!fs) {
        gl.DeleteShader(vs);
        return 0;
    }
    const GlUint prog = gl.CreateProgram();
    if (!prog) {
        gl.DeleteShader(vs);
        gl.DeleteShader(fs);
        return 0;
    }
    gl.AttachShader(prog, vs);
    gl.AttachShader(prog, fs);
    gl.LinkProgram(prog);
    GlInt linked = 0;
    gl.GetProgramiv(prog, kGlLinkStatus, &linked);
    if (!linked) {
        if (err_buf && err_cap > 1u && gl.GetProgramInfoLog) {
            GlSizei len = 0;
            gl.GetProgramInfoLog(prog, static_cast<GlSizei>(err_cap - 1u), &len, err_buf);
            err_buf[std::min<size_t>(static_cast<size_t>(std::max<GlSizei>(len, 0)), err_cap - 1u)] = '\0';
        }
        gl.DeleteShader(vs);
        gl.DeleteShader(fs);
        gl.DeleteProgram(prog);
        return 0;
    }
    gl.DeleteShader(vs);
    gl.DeleteShader(fs);
    return prog;
}

bool ensure_gl_rgba_texture(const Gles2Dispatch& gl,
                            GlUint& tex,
                            int32_t& cur_w,
                            int32_t& cur_h,
                            int32_t req_w,
                            int32_t req_h) noexcept {
    if (req_w <= 0 || req_h <= 0 || req_w > kMaxPostViewportDim || req_h > kMaxPostViewportDim) {
        return false;
    }
    if (tex != 0 && cur_w == req_w && cur_h == req_h) {
        return true;
    }
    if (tex == 0) {
        gl.GenTextures(1, &tex);
        if (tex == 0) return false;
        gl.BindTexture(kGlTexture2D, tex);
        gl.TexParameteri(kGlTexture2D, kGlTextureMinFilter, static_cast<GlInt>(kGlLinear));
        gl.TexParameteri(kGlTexture2D, kGlTextureMagFilter, static_cast<GlInt>(kGlLinear));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapS, static_cast<GlInt>(kGlClampToEdge));
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapT, static_cast<GlInt>(kGlClampToEdge));
    } else {
        gl.BindTexture(kGlTexture2D, tex);
    }
    gl.TexImage2D(kGlTexture2D, 0, static_cast<GlInt>(kGlRgba), req_w, req_h, 0,
                  kGlRgba, kGlUnsignedByte, nullptr);
    cur_w = req_w;
    cur_h = req_h;
    return true;
}

using NodeCreateFn = void* (*)();
using RendererRenderFn = void (*)(void* renderer);

void post_marker_draw_trampoline(void* node, void* renderer, const float* /*transform*/, uint32_t /*flags*/, uint16_t /*camera_mask*/) {
    if (auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire)) {
        svc->on_post_marker_draw(node, renderer);
    }
}

void managed_node_draw_trampoline(void* node, void* renderer, const float* transform, uint32_t flags, uint16_t camera_mask) {
    if (auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire)) {
        svc->on_managed_node_draw(node, renderer, transform, flags, camera_mask);
    }
}

using ShaderCreateByteArraysFn = void* (*)(const char* vsh_src, const char* fsh_src, bool with_vsh, bool flag);
using NodeShaderStateFn = void* (*)(void* node);
using ShaderSetFloatFn = void (*)(void* state, const bindings::GameStdString* name, float val);
using ShaderSetVec2Fn = void (*)(void* state, const bindings::GameStdString* name, const float* v2);
using ShaderSetVec4Fn = void (*)(void* state, const bindings::GameStdString* name, const float* v4);
using ShaderSetIntFn = void (*)(void* state, const bindings::GameStdString* name, int32_t val);
using ShaderSetTexFn = void (*)(void* state, const bindings::GameStdString* name, void* tex);
using ShaderRefreshFn = void (*)(void* program);
using DirectorInstFn = void* (*)();
using TexCacheGetFn = void* (*)(void* director);
using TexCacheLoadFn = void* (*)(void* cache, const bindings::GameStdString* path);
using Texture2DCtorFn = void (*)(void* tex);
using Texture2DInitWithDataFn = bool (*)(void* tex, const void* data, ptrdiff_t data_len,
                                         int32_t pixel_format, int32_t pixels_wide, int32_t pixels_high,
                                         const bindings::RawVec2* content_size);
using Texture2DSetTexParamsFn = void (*)(void* tex, const bindings::RawTexParams* params);
using RefRetainFn = void (*)(void* ref);
using RefReleaseFn = void (*)(void* ref);
using EventDispatcherRemoveFn = void (*)(void* dispatcher, void* listener);

constexpr const char* kDefaultSpriteVertSrc =
    "attribute vec4 a_position;\n"
    "attribute vec2 a_texCoord;\n"
    "attribute vec4 a_color;\n"
    "#ifdef GL_ES\n"
    "varying lowp vec4 v_fragmentColor;\n"
    "varying mediump vec2 v_texCoord;\n"
    "#else\n"
    "varying vec4 v_fragmentColor;\n"
    "varying vec2 v_texCoord;\n"
    "#endif\n"
    "void main() {\n"
    "    gl_Position = CC_PMatrix * a_position;\n"
    "    v_fragmentColor = a_color;\n"
    "    v_texCoord = a_texCoord;\n"
    "}\n";

constexpr const char* kUvTransformProgramKey = "__ark_internal_uv_transform__";
constexpr const char* kUvTransformVertSrc =
    "attribute vec4 a_position;\n"
    "attribute vec2 a_texCoord;\n"
    "attribute vec4 a_color;\n"
    "uniform vec4 u_arkUvTransform;\n"
    "#ifdef GL_ES\n"
    "varying lowp vec4 v_fragmentColor;\n"
    "varying mediump vec2 v_texCoord;\n"
    "#else\n"
    "varying vec4 v_fragmentColor;\n"
    "varying vec2 v_texCoord;\n"
    "#endif\n"
    "void main() {\n"
    "    gl_Position = CC_PMatrix * a_position;\n"
    "    v_fragmentColor = a_color;\n"
    "    vec2 uv = vec2(a_texCoord.x, 1.0 - a_texCoord.y);\n"
    "    uv = (uv + u_arkUvTransform.xy) * u_arkUvTransform.zw;\n"
    "    v_texCoord = vec2(uv.x, 1.0 - uv.y);\n"
    "}\n";
constexpr const char* kUvTransformFragSrc =
    "#ifdef GL_ES\n"
    "precision mediump float;\n"
    "#endif\n"
    "varying vec4 v_fragmentColor;\n"
    "varying vec2 v_texCoord;\n"
    "void main() {\n"
    "    gl_FragColor = v_fragmentColor * texture2D(CC_Texture0, v_texCoord);\n"
    "}\n";

struct StackGameString {
    std::string owned;
    bindings::GameStdString gs{};
    explicit StackGameString(std::string_view sv)
        : owned(sv), gs(bindings::GameStdString::make_borrowed(owned)) {}
    const bindings::GameStdString* ptr() const noexcept { return &gs; }
};

struct NativeEventFuncObj {
    void* const* vtable;
    GraphicsPostService* service;
};

#if defined(__APPLE__) && defined(__MACH__)
struct NativeEventStdFunc {
    alignas(8) uint8_t storage[0x18];
    void* f_ptr;
};
#else
struct NativeEventStdFunc {
    alignas(16) uint8_t storage[0x20];
    void* f_ptr;
};
#endif

void ev_fn_dtor(NativeEventFuncObj*) {}
void ev_fn_dtor_del(NativeEventFuncObj* self) { delete self; }
NativeEventFuncObj* ev_fn_clone_heap(const NativeEventFuncObj* self) { return new NativeEventFuncObj(*self); }
void ev_fn_clone_inplace(const NativeEventFuncObj* self, void* dst) { std::memcpy(dst, self, sizeof(*self)); }
void ev_fn_destroy(NativeEventFuncObj*) {}
void ev_fn_destroy_dealloc(NativeEventFuncObj* self) { delete self; }
void ev_fn_invoke(NativeEventFuncObj* self, void* /*event_custom_ptr_ref*/) {
    if (self && self->service) {
        self->service->notify_renderer_recreated();
    }
}
const void* ev_fn_target(const NativeEventFuncObj*, const void*) { return nullptr; }
const void* ev_fn_target_type(const NativeEventFuncObj*) { return nullptr; }

void* const kNativeEventFuncVtable[9] = {
    reinterpret_cast<void*>(&ev_fn_dtor),
    reinterpret_cast<void*>(&ev_fn_dtor_del),
    reinterpret_cast<void*>(&ev_fn_clone_heap),
    reinterpret_cast<void*>(&ev_fn_clone_inplace),
    reinterpret_cast<void*>(&ev_fn_destroy),
    reinterpret_cast<void*>(&ev_fn_destroy_dealloc),
    reinterpret_cast<void*>(&ev_fn_invoke),
    reinterpret_cast<void*>(&ev_fn_target),
    reinterpret_cast<void*>(&ev_fn_target_type),
};

using EventDispatcherAddCustomFn = void* (*)(void* dispatcher,
                                             const bindings::GameStdString* event_name,
                                             const NativeEventStdFunc* callback);

// Deterministic host/fallback software RGBA glyph rasterizer.
// Produces valid premultiplied RGBA8 bitmaps so rich-text layout, bounds, color spans,
// line wrapping, and zero-rebuild revision caching are thoroughly verifiable on host
// and gracefully available even when a platform native font bridge is not registered.
class SoftwareRichTextRasterizer final : public IRichTextRasterizer {
public:
    bool rasterize(const ArkRichTextDesc& desc, RichTextBitmap& out_bitmap) const override {
        out_bitmap = {};
        if (!desc.text_utf8 && desc.text_len > 0) return false;
        const size_t raw_len = desc.text_utf8
            ? (desc.text_len > 0 ? desc.text_len : std::strlen(desc.text_utf8))
            : 0u;
        const std::string_view raw_text(desc.text_utf8 ? desc.text_utf8 : "", raw_len);
        const uint32_t max_chars = desc.max_chars > 0 ? std::min(desc.max_chars, 16384u) : 4096u;
        const float font_px = std::clamp(desc.font_size > 1.0f ? desc.font_size : 24.0f, 6.0f, 256.0f);
        const float line_mult = std::clamp(desc.line_spacing > 0.25f ? desc.line_spacing : 1.2f, 0.5f, 4.0f);

        struct GlyphCell {
            uint32_t cp = 0;
            uint32_t rgba = 0xFFFFFFFFu;
            bool bold = false;
            bool italic = false;
        };

        std::vector<std::vector<GlyphCell>> lines(1);
        std::vector<uint32_t> color_stack{desc.base_rgba != 0u ? desc.base_rgba : 0xFFFFFFFFu};
        int bold_depth = (desc.flags & ARK_RICH_TEXT_FLAG_BOLD) ? 1 : 0;
        int italic_depth = (desc.flags & ARK_RICH_TEXT_FLAG_ITALIC) ? 1 : 0;
        const bool parse_tmp = (desc.flags & ARK_RICH_TEXT_FLAG_PARSE_TMP) != 0u;
        bool noparse = false;
        uint32_t emitted_chars = 0;

        auto push_cp = [&](uint32_t cp) {
            if (emitted_chars >= max_chars) return;
            if (cp == '\n') {
                lines.emplace_back();
                ++emitted_chars;
                return;
            }
            if (cp == 0x200Bu) { // ZWSP: zero-width, does not consume visible width
                return;
            }
            lines.back().push_back({cp, color_stack.back(), bold_depth > 0, italic_depth > 0});
            ++emitted_chars;
        };

        auto parse_hex_color = [](std::string_view tok, uint32_t base) -> std::optional<uint32_t> {
            if (tok.empty() || tok.front() != '#') return std::nullopt;
            tok.remove_prefix(1);
            auto hex_val = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
                if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
                return -1;
            };
            if (tok.size() == 6 || tok.size() == 8) {
                uint32_t v = 0;
                for (char c : tok) {
                    const int d = hex_val(c);
                    if (d < 0) return std::nullopt;
                    v = (v << 4) | static_cast<uint32_t>(d);
                }
                if (tok.size() == 6) {
                    return (v << 8) | (base & 0xFFu);
                }
                return v;
            }
            if (tok.size() == 3 || tok.size() == 4) {
                uint32_t nib[4]{0, 0, 0, base & 0xFFu};
                for (size_t i = 0; i < tok.size(); ++i) {
                    const int d = hex_val(tok[i]);
                    if (d < 0) return std::nullopt;
                    nib[i] = static_cast<uint32_t>(d * 17);
                }
                return (nib[0] << 24) | (nib[1] << 16) | (nib[2] << 8) | nib[3];
            }
            return std::nullopt;
        };

        size_t i = 0;
        while (i < raw_text.size() && emitted_chars < max_chars) {
            if (parse_tmp && raw_text[i] == '<') {
                const size_t close = raw_text.find('>', i + 1);
                if (close != std::string_view::npos && close - i <= 48) {
                    const std::string_view tag = raw_text.substr(i + 1, close - i - 1);
                    if (noparse) {
                        if (tag == "/noparse") {
                            noparse = false;
                            i = close + 1;
                            continue;
                        }
                    } else {
                        if (tag == "noparse") { noparse = true; i = close + 1; continue; }
                        if (tag == "b") { ++bold_depth; i = close + 1; continue; }
                        if (tag == "/b") { if (bold_depth > 0) --bold_depth; i = close + 1; continue; }
                        if (tag == "i") { ++italic_depth; i = close + 1; continue; }
                        if (tag == "/i") { if (italic_depth > 0) --italic_depth; i = close + 1; continue; }
                        if (tag == "br") { push_cp('\n'); i = close + 1; continue; }
                        if (tag == "nbsp") { push_cp(0x00A0u); i = close + 1; continue; }
                        if (tag == "zwsp") { push_cp(0x200Bu); i = close + 1; continue; }
                        if (tag == "/color") {
                            if (color_stack.size() > 1) color_stack.pop_back();
                            i = close + 1;
                            continue;
                        }
                        if (tag.starts_with("color=")) {
                            if (auto col = parse_hex_color(tag.substr(6), color_stack.back())) {
                                color_stack.push_back(*col);
                                i = close + 1;
                                continue;
                            }
                        }
                        if (tag.starts_with("size=") || tag == "/size" ||
                            tag.starts_with("alpha=") || tag == "/alpha" ||
                            tag == "u" || tag == "/u" || tag == "s" || tag == "/s") {
                            i = close + 1;
                            continue;
                        }
                    }
                }
            }
            // Decode next UTF-8 codepoint safely without splitting multi-byte sequences
            const uint8_t b0 = static_cast<uint8_t>(raw_text[i]);
            uint32_t cp = b0;
            size_t step = 1;
            if ((b0 & 0x80u) == 0u) {
                cp = b0;
                step = 1;
            } else if ((b0 & 0xE0u) == 0xC0u && i + 1 < raw_text.size()) {
                cp = ((b0 & 0x1Fu) << 6) | (static_cast<uint8_t>(raw_text[i + 1]) & 0x3Fu);
                step = 2;
            } else if ((b0 & 0xF0u) == 0xE0u && i + 2 < raw_text.size()) {
                cp = ((b0 & 0x0Fu) << 12) |
                     ((static_cast<uint8_t>(raw_text[i + 1]) & 0x3Fu) << 6) |
                     (static_cast<uint8_t>(raw_text[i + 2]) & 0x3Fu);
                step = 3;
            } else if ((b0 & 0xF8u) == 0xF0u && i + 3 < raw_text.size()) {
                cp = ((b0 & 0x07u) << 18) |
                     ((static_cast<uint8_t>(raw_text[i + 1]) & 0x3Fu) << 12) |
                     ((static_cast<uint8_t>(raw_text[i + 2]) & 0x3Fu) << 6) |
                     (static_cast<uint8_t>(raw_text[i + 3]) & 0x3Fu);
                step = 4;
            }
            i += step;
            if (cp == '\r') continue;
            push_cp(cp);
        }

        const uint32_t cell_w = std::max<uint32_t>(4u, static_cast<uint32_t>(std::lround(font_px * 0.6f)));
        const uint32_t cell_h = std::max<uint32_t>(6u, static_cast<uint32_t>(std::lround(font_px)));
        const uint32_t line_h = std::max<uint32_t>(cell_h, static_cast<uint32_t>(std::lround(font_px * line_mult)));

        // Optional simple word/character wrapping when max_width > 0
        if ((desc.flags & ARK_RICH_TEXT_FLAG_WORD_WRAP) != 0u && desc.max_width > static_cast<float>(cell_w)) {
            const uint32_t max_cols = std::max<uint32_t>(1u, static_cast<uint32_t>(desc.max_width) / cell_w);
            std::vector<std::vector<GlyphCell>> wrapped;
            for (auto& ln : lines) {
                if (ln.size() <= max_cols) {
                    wrapped.push_back(std::move(ln));
                    continue;
                }
                size_t pos = 0;
                while (pos < ln.size()) {
                    const size_t take = std::min<size_t>(max_cols, ln.size() - pos);
                    wrapped.emplace_back(ln.begin() + static_cast<ptrdiff_t>(pos),
                                         ln.begin() + static_cast<ptrdiff_t>(pos + take));
                    pos += take;
                }
            }
            lines = std::move(wrapped);
        }

        size_t max_line_cols = 0;
        for (const auto& ln : lines) max_line_cols = std::max(max_line_cols, ln.size());
        const uint32_t pad = 2u;
        uint32_t w = std::max<uint32_t>(4u, static_cast<uint32_t>(max_line_cols) * cell_w + pad * 2u);
        uint32_t h = std::max<uint32_t>(4u, static_cast<uint32_t>(lines.size()) * line_h + pad * 2u);
        if (desc.max_width > 0.0f) w = std::min<uint32_t>(w, static_cast<uint32_t>(std::ceil(desc.max_width)));
        if (desc.max_height > 0.0f) h = std::min<uint32_t>(h, static_cast<uint32_t>(std::ceil(desc.max_height)));
        w = std::clamp<uint32_t>(w, 4u, kMaxRasterBitmapDim);
        h = std::clamp<uint32_t>(h, 4u, kMaxRasterBitmapDim);

        out_bitmap.width = w;
        out_bitmap.height = h;
        out_bitmap.premultiplied = true;
        out_bitmap.rgba.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0u);

        for (size_t row = 0; row < lines.size(); ++row) {
            const auto& ln = lines[row];
            const uint32_t line_px_w = static_cast<uint32_t>(ln.size()) * cell_w;
            uint32_t start_x = pad;
            if (desc.h_align == ARK_RICH_TEXT_ALIGN_CENTER && w > line_px_w) {
                start_x = (w - line_px_w) / 2u;
            } else if (desc.h_align == ARK_RICH_TEXT_ALIGN_RIGHT && w > line_px_w + pad) {
                start_x = w - line_px_w - pad;
            }
            const uint32_t start_y = pad + static_cast<uint32_t>(row) * line_h;
            if (start_y >= h) break;

            for (size_t col = 0; col < ln.size(); ++col) {
                const auto& g = ln[col];
                if (g.cp == ' ' || g.cp == 0x00A0u || g.cp == '\t') continue;
                const uint32_t gx = start_x + static_cast<uint32_t>(col) * cell_w;
                if (gx >= w) break;

                const uint8_t a = static_cast<uint8_t>(g.rgba & 0xFFu);
                const uint8_t r = static_cast<uint8_t>((((g.rgba >> 24) & 0xFFu) * a) / 255u);
                const uint8_t gr = static_cast<uint8_t>((((g.rgba >> 16) & 0xFFu) * a) / 255u);
                const uint8_t b = static_cast<uint8_t>((((g.rgba >> 8) & 0xFFu) * a) / 255u);

                // Deterministic glyph stroke pattern inside [gx+1, gx+cell_w-1) x [start_y+1, start_y+cell_h-1)
                const uint32_t gw = std::max<uint32_t>(1u, cell_w > 2u ? cell_w - 2u : 1u);
                const uint32_t gh = std::max<uint32_t>(1u, cell_h > 2u ? cell_h - 2u : 1u);
                const uint32_t hash = (g.cp * 2654435761u) ^ (g.bold ? 0xA5A5u : 0u);
                for (uint32_t dy = 0; dy < gh && (start_y + 1u + dy) < h; ++dy) {
                    const uint32_t slant = g.italic ? ((gh - 1u - dy) / 4u) : 0u;
                    for (uint32_t dx = 0; dx < gw && (gx + 1u + dx + slant) < w; ++dx) {
                        const bool border = (dx == 0 || dy == 0 || dx + 1u == gw || dy + 1u == gh);
                        const bool bit = ((hash >> ((dx + dy * 3u) & 31u)) & 1u) != 0u;
                        if (border || bit || g.bold) {
                            const size_t idx =
                                (static_cast<size_t>(start_y + 1u + dy) * w + (gx + 1u + dx + slant)) * 4u;
                            out_bitmap.rgba[idx + 0] = r;
                            out_bitmap.rgba[idx + 1] = gr;
                            out_bitmap.rgba[idx + 2] = b;
                            out_bitmap.rgba[idx + 3] = a;
                        }
                    }
                }
            }
        }
        return true;
    }
};

} // namespace

// Optional fragment sources are owned by the attaching client. This service
// only manages the shared quad, textures, targets and context lifetime.
struct ScreenFilter {
    std::string source;
    GlUint program = 0;
    GlInt pos = -1, uv = -1;
    GlInt image = -1, aux = -1, viewport = -1, params = -1, has_aux = -1;
};

struct FilterTarget {
    GlUint texture = 0;
    int32_t width = 0, height = 0;
};

struct GraphicsPostService::PostPassGpuState {
    ScreenFilter depth, flow, temporal;
    FilterTarget filtered, velocity, previous, integrated, depth_copy;
    GlUint depth_fbo = 0;
    GlEnum depth_format = 0;
    bool history_valid = false;
    bool separate_targets = false;
    Gles2Dispatch gl{};
    bool gl_loaded = false;
    bool initialized = false;
    bool failed = false;
    bool context_lost = false;
    GlUint vbo = 0;
    GlUint fbo = 0;
    GlUint comp_prog = 0;
    GlUint bloom_prog = 0;
    GlUint scene_tex = 0;
    int32_t scene_w = 0;
    int32_t scene_h = 0;
    std::array<GlUint, kBloomLevels> bloom_down{};
    std::array<GlUint, kBloomLevels> bloom_up{};
    std::array<int32_t, kBloomLevels> bloom_down_w{};
    std::array<int32_t, kBloomLevels> bloom_down_h{};
    std::array<int32_t, kBloomLevels> bloom_up_w{};
    std::array<int32_t, kBloomLevels> bloom_up_h{};
    uint32_t bloom_levels_last = 0;

    GlInt a_comp_pos = 0;
    GlInt a_comp_uv = 1;
    GlInt a_bloom_pos = 0;
    GlInt a_bloom_uv = 1;
    GlInt u_comp_effects = -1;
    GlInt u_comp_lens = -1;
    GlInt u_comp_vignette = -1;
    GlInt u_comp_chroma = -1;
    GlInt u_comp_grain = -1;
    GlInt u_comp_grain_int = -1;
    GlInt u_comp_bloom = -1;
    GlInt u_comp_grade = -1;
    GlInt u_comp_viewport = -1;
    GlInt u_comp_scene_size = -1;
    GlInt u_comp_bloom_size = -1;
    GlInt u_comp_exposure = -1;
    GlInt u_comp_scene_tex = -1;
    GlInt u_comp_bloom_tex = -1;

    GlInt u_bloom_mode = -1;
    GlInt u_bloom_thresh = -1;
    GlInt u_bloom_params = -1;
    GlInt u_bloom_src_size = -1;
    GlInt u_bloom_src_tex = -1;
    GlInt u_bloom_lrg_tex = -1;
};

struct GraphicsPostService::PostPassSlot {
    bool active = false;
    uint64_t pass_id = 0;
    std::string owner_mod_id;
    uint64_t scene_handle = kInvalidNodeHandle;
    uint64_t marker_handle = kInvalidNodeHandle;
    void* marker_raw_node = nullptr;
    void** marker_orig_vtable = nullptr;
    std::vector<void*> shadow_vtable_storage;
    int32_t z_order = 0;
    uint32_t requested_mask = 0;
    uint32_t supported_mask = 0;
    ArkPostProcessState state{};
    uint32_t grain_frame_counter = 0;
    uint64_t draw_count = 0;
    uint64_t bypass_count = 0;
    uint64_t flush_count = 0;
    uint64_t recreate_count = 0;
    PostPassGpuState gpu{};
};

struct GraphicsPostService::ManagedDrawHook {
    using DrawFn = void (*)(void*, void*, const float*, uint32_t, uint16_t);
    uint64_t handle = kInvalidNodeHandle;
    void* raw_node = nullptr;
    void** orig_vtable = nullptr;
    std::vector<void*> shadow_vtable_storage;
    DrawFn orig_draw = nullptr;
};

GraphicsPostService::GraphicsPostService(IUiBridgePort* ui,
                                         IGameplayPort* gameplay,
                                         ISandboxIsolationPort* isolation,
                                         core::IModBusFacet* mod_bus_facet,
                                         core::ILogger* logger)
    : ui_(ui),
      gameplay_(gameplay),
      isolation_(isolation),
      mod_bus_facet_(mod_bus_facet),
      logger_(logger),
      rasterizer_(std::make_shared<SoftwareRichTextRasterizer>()) {
    prev_c_abi_owner_ = graphics_post_globals().c_abi_owner.exchange(this, std::memory_order_acq_rel);
    init_exported_api_table();
}

GraphicsPostService::~GraphicsPostService() {
    unbind();
    GraphicsPostService* expected = this;
    graphics_post_globals().c_abi_owner.compare_exchange_strong(
        expected, prev_c_abi_owner_, std::memory_order_acq_rel);
}

void GraphicsPostService::log(ArkLogLevel level, std::string_view msg) const {
    if (logger_) logger_->log(level, "GraphicsPost", msg);
}

void GraphicsPostService::set_platform_rasterizer(std::shared_ptr<IRichTextRasterizer> rasterizer) {
    std::lock_guard lock(mutex_);
    const bool ready = static_cast<bool>(rasterizer);
    rasterizer_ = rasterizer ? std::move(rasterizer) : std::make_shared<SoftwareRichTextRasterizer>();
    platform_rasterizer_ready_.store(ready, std::memory_order_release);
}

void GraphicsPostService::set_gl_proc_loader(GlProcLoaderFn loader) {
    std::lock_guard lock(mutex_);
    gl_proc_loader_ = std::move(loader);
    gl_caps_probed_.store(false, std::memory_order_release);
    probe_gl_capabilities_locked();
}

void GraphicsPostService::set_renderer_flush_hook_for_test(std::function<void(void*)> fn) {
    std::lock_guard lock(mutex_);
    test_renderer_flush_hook_ = std::move(fn);
}

void GraphicsPostService::set_text_upload_hook_for_test(std::function<bool(uint64_t, const RichTextBitmap&)> fn) {
    std::lock_guard lock(mutex_);
    test_text_upload_hook_ = std::move(fn);
}

void GraphicsPostService::set_program_compile_hook_for_test(std::function<bool(std::string_view, std::string_view)> fn) {
    std::lock_guard lock(mutex_);
    test_program_compile_hook_ = std::move(fn);
}

void GraphicsPostService::set_depth_clip_renderer_recreated_callback(std::function<void()> cb) {
    std::lock_guard lock(mutex_);
    depth_clip_recreated_cb_ = std::move(cb);
}

void GraphicsPostService::probe_gl_capabilities_locked() noexcept {
    if (!gl_proc_loader_) return;
    using GetStringFn = const unsigned char* (*)(GlEnum);
    using BlendEqFn = void (*)(GlEnum);
    auto get_str = reinterpret_cast<GetStringFn>(gl_proc_loader_("glGetString"));
    auto blend_eq = reinterpret_cast<BlendEqFn>(gl_proc_loader_("glBlendEquation"));
    const bool has_copy_tex = gl_proc_loader_("glCopyTexSubImage2D") != nullptr &&
                              gl_proc_loader_("glTexImage2D") != nullptr;

    if (!gpu_feature_flags_overridden_.load(std::memory_order_acquire)) {
        grab_pass_supported_.store(has_copy_tex, std::memory_order_release);
    }
    if (!get_str) return;
    const unsigned char* raw_ext = get_str(kGlExtensions);
    const unsigned char* raw_ver = get_str(kGlVersion);
    if (!raw_ext && !raw_ver) {
        // GL context is not current yet; keep gl_caps_probed_ == false so first GL-thread draw retries.
        return;
    }
    const std::string_view ext_sv = raw_ext ? reinterpret_cast<const char*>(raw_ext) : "";
    const std::string_view ver_sv = raw_ver ? reinterpret_cast<const char*>(raw_ver) : "";
    if (!gpu_feature_flags_overridden_.load(std::memory_order_acquire)) {
        const bool has_ext_fb = has_gl_extension_token(ext_sv, "GL_EXT_shader_framebuffer_fetch");
        const bool has_arm_fb = has_gl_extension_token(ext_sv, "GL_ARM_shader_framebuffer_fetch");
        const bool is_gles3 = (ver_sv.find("OpenGL ES 3.") != std::string_view::npos);
        const bool has_minmax = has_gl_extension_token(ext_sv, "GL_EXT_blend_minmax");
        fb_fetch_supported_.store(has_ext_fb, std::memory_order_release);
        fb_fetch_arm_supported_.store(has_arm_fb, std::memory_order_release);
        blend_eq_supported_.store(blend_eq != nullptr && (is_gles3 || has_minmax), std::memory_order_release);
    }
    gl_caps_probed_.store(true, std::memory_order_release);
}

ArkGraphicsPostStatus GraphicsPostService::authenticate_ctx(const ArkModContext* ctx,
                                                            std::string_view& out_mod_id,
                                                            core::OwnerToken& out_owner) const noexcept {
    if (!ctx) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (mod_bus_facet_) {
        out_owner = mod_bus_facet_->authenticate_context(ctx);
        if (!out_owner || !out_owner->active()) return ARK_GRAPHICS_POST_INVALID_ARG;
        out_mod_id = out_owner->mod_id;
        return ARK_GRAPHICS_POST_OK;
    }
    out_owner = core::current_owner();
    if (out_owner && !out_owner->active()) return ARK_GRAPHICS_POST_INVALID_ARG;
    out_mod_id = out_owner ? std::string_view(out_owner->mod_id) : std::string_view("test.caller");
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::check_write_gate(const ArkModContext* ctx,
                                                            std::string_view op,
                                                            std::string_view* out_mod_id,
                                                            bool hot_path) const {
    std::string_view mod_id;
    core::OwnerToken owner;
    if (const auto st = authenticate_ctx(ctx, mod_id, owner); st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (!isolation_ || isolation_->sandbox_mode() != ARK_SANDBOX_OFFLINE) {
        write_latched_ = false;
        write_latched_owner_.reset();
        return ARK_GRAPHICS_POST_OFFLINE_REQUIRED;
    }
    const uint64_t run_id = (gameplay_ && gameplay_->is_active()) ? gameplay_->run_snapshot().run_id : 0u;
    const core::OwnerToken& eff_owner = owner ? owner : core::current_owner();
    if (hot_path && write_latched_ && write_latched_run_id_ == run_id &&
        write_latched_owner_ == eff_owner) {
        if (out_mod_id) *out_mod_id = mod_id;
        return ARK_GRAPHICS_POST_OK;
    }
    void* scene_ptr = gameplay_ ? gameplay_->active_scene() : nullptr;
    core::OwnerScope owner_scope(eff_owner);
    if (!isolation_->protect_write(scene_ptr, run_id, op)) {
        write_latched_ = false;
        write_latched_owner_.reset();
        return ARK_GRAPHICS_POST_OFFLINE_REQUIRED;
    }
    write_latched_ = true;
    write_latched_run_id_ = run_id;
    write_latched_owner_ = eff_owner;
    if (out_mod_id) *out_mod_id = mod_id;
    return ARK_GRAPHICS_POST_OK;
}

void GraphicsPostService::init_exported_api_table() {
    const auto get_capabilities_fn = []() -> uint32_t {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->get_capabilities() : 0u;
    };
    const auto create_textured_sprite_fn = [](const ArkModContext* ctx, uint64_t parent_handle,
                                              const char* asset_vfs_path, const ArkSpriteCreateDesc* desc,
                                              uint64_t* out_handle) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->create_textured_sprite(ctx, parent_handle, asset_vfs_path, desc, out_handle)
                   : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto destroy_node_fn = [](const ArkModContext* ctx, uint64_t handle) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->destroy_node(ctx, handle) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_node_blend_func_fn = [](const ArkModContext* ctx, uint64_t handle,
                                           uint32_t src, uint32_t dst) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_node_blend_func(ctx, handle, src, dst) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_node_blend_eq_fn = [](const ArkModContext* ctx, uint64_t handle,
                                         uint32_t eq) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_node_blend_equation(ctx, handle, eq) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_node_global_z_fn = [](const ArkModContext* ctx, uint64_t handle,
                                         float z) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_node_global_z(ctx, handle, z) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_node_cascade_color_fn = [](const ArkModContext* ctx, uint64_t handle,
                                              bool en) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_node_cascade_color(ctx, handle, en) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_sprite_flipped_fn = [](const ArkModContext* ctx, uint64_t handle,
                                          bool fx, bool fy) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_sprite_flipped(ctx, handle, fx, fy) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_sprite_texture_rect_fn = [](const ArkModContext* ctx, uint64_t handle,
                                               float x, float y, float w, float h) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_sprite_texture_rect(ctx, handle, x, y, w, h) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_sprite_uv_transform_fn = [](const ArkModContext* ctx, uint64_t handle,
                                               float ox, float oy, float sx, float sy) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_sprite_uv_transform(ctx, handle, ox, oy, sx, sy) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_clipping_params_fn = [](const ArkModContext* ctx, uint64_t handle,
                                           bool inv, float thr) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_clipping_params(ctx, handle, inv, thr) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto compile_custom_program_fn = [](const ArkModContext* ctx, const char* key,
                                              const char* vert, const char* frag) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->compile_custom_program(ctx, key, vert, frag) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto apply_program_to_handle_fn = [](const ArkModContext* ctx, uint64_t handle,
                                               const char* key) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->apply_program_to_handle(ctx, handle, key) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_uniform_float_fn = [](const ArkModContext* ctx, uint64_t handle,
                                         const char* u, float v) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_handle_uniform_float(ctx, handle, u, v) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_uniform_vec2_fn = [](const ArkModContext* ctx, uint64_t handle,
                                        const char* u, float x, float y) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_handle_uniform_vec2(ctx, handle, u, x, y) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_uniform_vec4_fn = [](const ArkModContext* ctx, uint64_t handle,
                                        const char* u, float x, float y, float z, float w) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_handle_uniform_vec4(ctx, handle, u, x, y, z, w) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_uniform_int_fn = [](const ArkModContext* ctx, uint64_t handle,
                                       const char* u, int32_t v) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_handle_uniform_int(ctx, handle, u, v) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_uniform_tex_fn = [](const ArkModContext* ctx, uint64_t handle,
                                       const char* u, const char* path) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_handle_uniform_texture(ctx, handle, u, path) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto rasterize_rich_text_fn = [](const ArkModContext* ctx, uint64_t handle,
                                           const ArkRichTextDesc* desc,
                                           uint32_t* out_w, uint32_t* out_h) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->rasterize_rich_text_to_sprite(ctx, handle, desc, out_w, out_h)
                   : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto reg_rr_cb_fn = [](const ArkModContext* ctx, ArkRendererRecreatedFn cb,
                                 void* ud, uint64_t* out_token) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->register_renderer_recreated_callback(ctx, cb, ud, out_token)
                   : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto unreg_rr_cb_fn = [](const ArkModContext* ctx, uint64_t token) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->unregister_renderer_recreated_callback(ctx, token)
                   : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto unregister_mod_fn = [](const char* mod_id) {
        if (auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire); svc && mod_id) {
            svc->unregister_mod(mod_id);
        }
    };
    const auto post_attach_fn = [](const ArkModContext* ctx, uint64_t scene_h, int32_t z_order,
                                   uint32_t requested_mask, uint32_t* out_supported_mask,
                                   uint64_t* out_pass_id) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->post_attach(ctx, scene_h, z_order, requested_mask, out_supported_mask, out_pass_id)
                   : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto post_update_fn = [](const ArkModContext* ctx, uint64_t pass_id,
                                   const ArkPostProcessState* state, bool discontinuity) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->post_update(ctx, pass_id, state, discontinuity) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto post_release_fn = [](const ArkModContext* ctx, uint64_t pass_id) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->post_release(ctx, pass_id) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_handle_color_fn = [](const ArkModContext* ctx, uint64_t handle,
                                        uint8_t r, uint8_t g, uint8_t b) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_handle_color(ctx, handle, r, g, b) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_node_grab_pass_fn = [](const ArkModContext* ctx, uint64_t handle,
                                          bool enabled) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_node_grab_pass_enabled(ctx, handle, enabled) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto set_node_order_fn = [](const ArkModContext* ctx, uint64_t handle, int32_t local_z,
                                      float global_z, uint32_t mask) -> ArkGraphicsPostStatus {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->set_node_order(ctx, handle, local_z, global_z, mask) : ARK_GRAPHICS_POST_UNAVAILABLE;
    };
    const auto get_renderer_gen_fn = []() -> uint64_t {
        auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
        return svc ? svc->get_renderer_generation() : 0u;
    };

    exported_api_ = idl::make_ArkGraphicsPostAPI(
        get_capabilities_fn,
        create_textured_sprite_fn,
        destroy_node_fn,
        set_node_blend_func_fn,
        set_node_blend_eq_fn,
        set_node_global_z_fn,
        set_node_cascade_color_fn,
        set_sprite_flipped_fn,
        set_sprite_texture_rect_fn,
        set_sprite_uv_transform_fn,
        set_clipping_params_fn,
        compile_custom_program_fn,
        apply_program_to_handle_fn,
        set_uniform_float_fn,
        set_uniform_vec2_fn,
        set_uniform_vec4_fn,
        set_uniform_int_fn,
        set_uniform_tex_fn,
        rasterize_rich_text_fn,
        reg_rr_cb_fn,
        unreg_rr_cb_fn,
        unregister_mod_fn,
        post_attach_fn,
        post_update_fn,
        post_release_fn,
        set_handle_color_fn,
        set_node_grab_pass_fn,
        get_renderer_gen_fn,
        set_node_order_fn,
        [](const ArkModContext* ctx, uint64_t scene, int32_t order, uint32_t requested,
           const char* depth, const char* flow, const char* temporal, uint32_t* mask, uint64_t* id) {
            auto* svc = graphics_post_globals().c_abi_owner.load(std::memory_order_acquire);
            return svc ? svc->post_attach(ctx, scene, order, requested, mask, id, depth, flow, temporal)
                       : ARK_GRAPHICS_POST_UNAVAILABLE;
        });
}

bool GraphicsPostService::bind_host(const core::IBinaryImage& image,
                                    core::ModBus* mod_bus,
                                    const core::RttiResolver* rtti) {
    bindings_.set_from_image(image);
    using G = bindings::GraphicsMediaSignatures;
    using F = bindings::CocosFactorySignatures;
    core::SignatureResolver sig(image);
    auto v = [&](const core::VerifiedEntry& e) -> uintptr_t {
        auto hit = sig.verify_entry(e);
        return hit ? *hit : 0;
    };

    shader_create_addr_     = v(G::kGLProgramCreate);
    node_shader_state_addr_ = v(G::kNodeShaderState);
    shader_state_create_addr_ = v(G::kGLProgramStateCreate);
    shader_set_float_addr_  = v(G::kShaderSetFloat);
    shader_set_vec2_addr_   = v(G::kShaderSetVec2);
    shader_set_vec4_addr_   = v(G::kShaderSetVec4);
    shader_set_int_addr_    = v(G::kShaderSetInt);
    shader_set_tex_addr_    = v(G::kShaderSetTexture);
    shader_refresh_addr_    = v(G::kShaderRefresh);
    director_inst_addr_     = v(F::kDirectorGetInstance);
    renderer_render_addr_   = v(F::kRendererRender);
    renderer_add_cmd_addr_  = v(F::kRendererAddCommand);
    node_create_addr_       = v(F::kNodeCreate);
    tex_cache_get_addr_     = v(G::kTextureCacheGet);
    tex_cache_load_addr_    = v(G::kTextureCacheLoad);
    tex_ctor_addr_          = v(F::kTexture2DCtor);
    tex_init_data_addr_     = v(F::kTexture2DInitWithData);
    tex_set_params_addr_    = v(F::kTexture2DSetTexParameters);
    sprite_create_tex_addr_ = v(F::kSpriteCreateWithTexture);
    label_create_addr_      = v(F::kLabelCreate);
    ed_add_custom_addr_     = v(F::kEventDispatcherAddCustomListener);
    ed_remove_listener_addr_= v(F::kEventDispatcherRemoveListener);
    ref_retain_addr_        = v(F::kRefRetain);
    ref_release_addr_       = v(F::kRefRelease);

    draw_tables_.clear();
    if (rtti) {
        for (const auto& [_, cls] : rtti->classes()) {
            if (cls.vfunc_count() >= bindings_.get().cocos_node.expected_slot_count) {
                draw_tables_.emplace(cls.vtable_vaddr, DrawTable{cls.vfunc_count(), cls.vtable_prefix_slots});
            }
        }
        if (const auto* sp = rtti->find_class("N7cocos2d6SpriteE")) sprite_vt_ = sp->vtable_vaddr;
        if (const auto* ds = rtti->find_class("DeformableSprite")) deformable_sprite_vt_ = ds->vtable_vaddr;
    }

    graphics_post_globals().c_abi_owner.store(this, std::memory_order_release);
    mod_bus_ = mod_bus;
    if (mod_bus_) {
        idl::export_api(*mod_bus_, exported_api_);
    }
    return true;
}

void GraphicsPostService::unexport_from_mod_bus() {
    remove_native_renderer_listener();
    if (mod_bus_) {
        idl::unexport_api(*mod_bus_, exported_api_);
        mod_bus_ = nullptr;
    }
    GraphicsPostService* expected = this;
    graphics_post_globals().c_abi_owner.compare_exchange_strong(
        expected, prev_c_abi_owner_, std::memory_order_acq_rel);
}

void GraphicsPostService::unbind() {
    unexport_from_mod_bus();
    std::vector<void*> refs_to_release;
    std::vector<uint64_t> nodes_to_remove;
    {
        std::lock_guard lock(mutex_);
        for (auto& slot_ptr : post_passes_) {
            if (slot_ptr && slot_ptr->active) {
                destroy_post_pass_slot_locked(*slot_ptr, /*context_lost=*/false, nodes_to_remove);
            }
            slot_ptr.reset();
        }
        release_grab_gpu_locked(/*context_lost=*/false);
        for (auto& [_, hk] : managed_draw_hooks_) {
            if (hk && hk->raw_node && hk->orig_vtable && ui_ && ui_->raw_node_of(hk->handle) == hk->raw_node) {
                *reinterpret_cast<void***>(hk->raw_node) = hk->orig_vtable;
            }
        }
        managed_draw_hooks_.clear();
        if (depth_clip_native_state_) {
            refs_to_release.push_back(depth_clip_native_state_);
            depth_clip_native_state_ = nullptr;
        }
        if (depth_clip_native_program_) {
            refs_to_release.push_back(depth_clip_native_program_);
            depth_clip_native_program_ = nullptr;
        }
        depth_clip_compiled_gen_ = 0;
        for (const auto& [_, rec] : handles_) {
            if (rec.owned_texture) refs_to_release.push_back(rec.owned_texture);
        }
        for (const auto& [_, prog] : programs_) {
            if (prog.native_program) refs_to_release.push_back(prog.native_program);
        }
        handles_.clear();
        last_bitmaps_.clear();
        programs_.clear();
        renderer_callbacks_.clear();
    }
    if (ui_) {
        for (uint64_t h : nodes_to_remove) (void)ui_->remove_node(h);
    }
    for (void* r : refs_to_release) release_native_ref(r);
}

uint32_t GraphicsPostService::get_capabilities() const noexcept {
    uint32_t caps = ARK_GRAPHICS_POST_CAP_BLEND_FUNC |
                    ARK_GRAPHICS_POST_CAP_GLOBAL_Z |
                    ARK_GRAPHICS_POST_CAP_RENDERER_RECREATED |
                    ARK_GRAPHICS_POST_CAP_FULLSCREEN_POST |
                    ARK_GRAPHICS_POST_CAP_HANDLE_COLOR;
    if (ui_ && (!ui_->has_native_cocos_nodes() || platform_rasterizer_ready_.load(std::memory_order_acquire))) {
        caps |= ARK_GRAPHICS_POST_CAP_TEXT_RASTER;
    }
    if (ui_ && (!ui_->has_native_cocos_nodes() ||
                (shader_create_addr_ && shader_state_create_addr_ && node_shader_state_addr_ && shader_set_vec4_addr_ &&
                 ref_retain_addr_ && ref_release_addr_))) {
        caps |= ARK_GRAPHICS_POST_CAP_CUSTOM_SHADER;
    }
    if (blend_eq_supported_.load(std::memory_order_acquire)) {
        caps |= ARK_GRAPHICS_POST_CAP_BLEND_EQUATION;
    }
    if (fb_fetch_supported_.load(std::memory_order_acquire)) {
        caps |= ARK_GRAPHICS_POST_CAP_FB_FETCH;
    }
    if (fb_fetch_arm_supported_.load(std::memory_order_acquire)) {
        caps |= ARK_GRAPHICS_POST_CAP_FB_FETCH_ARM;
    }
    if (grab_pass_supported_.load(std::memory_order_acquire)) {
        caps |= ARK_GRAPHICS_POST_CAP_GRAB_PASS;
    }
    if (tex_set_params_addr_ != 0 || ui_ != nullptr) {
        caps |= ARK_GRAPHICS_POST_CAP_UV_REPEAT;
    }
    if (label_create_addr_ != 0) {
        caps |= ARK_GRAPHICS_POST_CAP_NATIVE_LABEL;
    }
    return caps;
}

void GraphicsPostService::release_native_ref(void* ref) const {
    if (ref && ref_release_addr_) {
        reinterpret_cast<RefReleaseFn>(ref_release_addr_)(ref);
    }
}

void* GraphicsPostService::compile_native_program(std::string_view vert_src, std::string_view frag_src) const {
    if (!ui_ || !ui_->has_native_cocos_nodes() || !shader_create_addr_ || frag_src.empty()) return nullptr;
    const std::string v_owned(vert_src.empty() ? std::string_view(kDefaultSpriteVertSrc) : vert_src);
    const std::string f_owned(frag_src);
    void* prog = reinterpret_cast<ShaderCreateByteArraysFn>(shader_create_addr_)(
        v_owned.c_str(), f_owned.c_str(), true, false);
    if (prog && ref_retain_addr_) {
        reinterpret_cast<RefRetainFn>(ref_retain_addr_)(prog);
    }
    return prog;
}

bool GraphicsPostService::bind_native_program(void* node, void* program) const {
    if (!node || !program || !shader_state_create_addr_ || !node_shader_state_addr_) return false;
    // Node::setGLProgram uses the program-wide state cache. Uniforms belong to
    // the sprite, so create an autoreleased state and let the node retain it.
    using CreateState = void* (*)(void*);
    void* state = reinterpret_cast<CreateState>(shader_state_create_addr_)(program);
    if (!state) return false;
    bindings::CocosNodeView(node, bindings_.get()).set_gl_program_state_vcall(state);
    return reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(node) == state;
}

void* GraphicsPostService::load_texture_2d(std::string_view vfs_path) const {
    if (vfs_path.empty() || !director_inst_addr_ || !tex_cache_get_addr_ || !tex_cache_load_addr_) {
        return nullptr;
    }
    void* director = reinterpret_cast<DirectorInstFn>(director_inst_addr_)();
    if (!director) return nullptr;
    void* tex_cache = reinterpret_cast<TexCacheGetFn>(tex_cache_get_addr_)(director);
    if (!tex_cache) return nullptr;
    StackGameString gs(vfs_path);
    return reinterpret_cast<TexCacheLoadFn>(tex_cache_load_addr_)(tex_cache, gs.ptr());
}

void* GraphicsPostService::upload_rgba_texture(const RichTextBitmap& bitmap, uint32_t wrap_mode) const {
    if (!ui_ || !ui_->has_native_cocos_nodes() || !tex_ctor_addr_ || !tex_init_data_addr_ ||
        bitmap.width == 0 || bitmap.height == 0 || bitmap.rgba.empty()) {
        return nullptr;
    }
    // Allocate Texture2D safely with generous headroom (Cocos2d-x 3.12 Texture2D <= 0xB0 bytes).
    void* tex = std::calloc(1u, 0x100u);
    if (!tex) return nullptr;
    reinterpret_cast<Texture2DCtorFn>(tex_ctor_addr_)(tex);
    const bindings::RawVec2 content_sz{static_cast<float>(bitmap.width), static_cast<float>(bitmap.height)};
    const bool ok = reinterpret_cast<Texture2DInitWithDataFn>(tex_init_data_addr_)(
        tex,
        bitmap.rgba.data(),
        static_cast<ptrdiff_t>(bitmap.rgba.size()),
        kCocosPixelFormatRgba8888,
        static_cast<int32_t>(bitmap.width),
        static_cast<int32_t>(bitmap.height),
        &content_sz);
    if (!ok) {
        release_native_ref(tex);
        return nullptr;
    }
    if (tex_set_params_addr_) {
        const uint32_t wrap = (wrap_mode == ARK_TEX_WRAP_REPEAT) ? kGlRepeat : kGlClampToEdge;
        const bindings::RawTexParams params{kGlLinear, kGlLinear, wrap, wrap};
        reinterpret_cast<Texture2DSetTexParamsFn>(tex_set_params_addr_)(tex, &params);
    }
    return tex;
}

void GraphicsPostService::apply_texture_wrap_mode(void* raw_sprite, uint32_t wrap_mode) const {
    if (!ui_ || !ui_->has_native_cocos_nodes() || !raw_sprite || !tex_set_params_addr_) return;
    const uintptr_t vt = reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(raw_sprite));
    if (!vt || (vt != sprite_vt_ && vt != deformable_sprite_vt_)) {
        return;
    }
    void* tex = bindings::CocosSpriteView(raw_sprite, bindings_.get()).get_texture_vcall();
    if (!tex) return;
    const uint32_t wrap = (wrap_mode == ARK_TEX_WRAP_REPEAT) ? kGlRepeat : kGlClampToEdge;
    const bindings::RawTexParams params{kGlLinear, kGlLinear, wrap, wrap};
    reinterpret_cast<Texture2DSetTexParamsFn>(tex_set_params_addr_)(tex, &params);
}

void GraphicsPostService::install_native_renderer_listener() {
    if (!ui_ || !ui_->has_native_cocos_nodes() || !director_inst_addr_ || !ed_add_custom_addr_ ||
        native_renderer_listener_) {
        return;
    }
    void* director = reinterpret_cast<DirectorInstFn>(director_inst_addr_)();
    if (!director) return;
    void* dispatcher = bindings::DirectorView(director, bindings_.get()).event_dispatcher();
    if (!dispatcher) return;

    NativeEventStdFunc fn_buf{};
    auto* obj = reinterpret_cast<NativeEventFuncObj*>(fn_buf.storage);
    obj->vtable = kNativeEventFuncVtable;
    obj->service = this;
    fn_buf.f_ptr = fn_buf.storage;

    StackGameString ev_name("event_renderer_recreated");
    native_renderer_listener_ = reinterpret_cast<EventDispatcherAddCustomFn>(ed_add_custom_addr_)(
        dispatcher, ev_name.ptr(), &fn_buf);
}

void GraphicsPostService::remove_native_renderer_listener() {
    if (!ui_ || !ui_->has_native_cocos_nodes() || !native_renderer_listener_ ||
        !director_inst_addr_ || !ed_remove_listener_addr_) {
        native_renderer_listener_ = nullptr;
        return;
    }
    void* director = reinterpret_cast<DirectorInstFn>(director_inst_addr_)();
    if (director) {
        void* dispatcher = bindings::DirectorView(director, bindings_.get()).event_dispatcher();
        if (dispatcher) {
            reinterpret_cast<EventDispatcherRemoveFn>(ed_remove_listener_addr_)(
                dispatcher, native_renderer_listener_);
        }
    }
    native_renderer_listener_ = nullptr;
}

ArkGraphicsPostStatus GraphicsPostService::create_textured_sprite(const ArkModContext* ctx,
                                                                  uint64_t parent_handle,
                                                                  const char* asset_vfs_path,
                                                                  const ArkSpriteCreateDesc* desc,
                                                                  uint64_t* out_handle) {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "create_textured_sprite", &mod_id); st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (!out_handle || parent_handle == kInvalidNodeHandle) return ARK_GRAPHICS_POST_INVALID_ARG;
    *out_handle = kInvalidNodeHandle;
    if (desc && desc->struct_size != sizeof(ArkSpriteCreateDesc)) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(parent_handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (!track_owner(mod_id)) return ARK_GRAPHICS_POST_UNAVAILABLE;

    {
        std::lock_guard lock(mutex_);
        const bool exempt = core::current_owner() && core::current_owner()->budget().is_unbounded();
        if (!exempt && handles_.size() >= kMaxManagedNodesPerService) return ARK_GRAPHICS_POST_LIMIT_EXCEEDED;
    }

    const ArkSpriteCreateDesc d = desc ? *desc : ArkSpriteCreateDesc{
        static_cast<uint32_t>(sizeof(ArkSpriteCreateDesc)),
        ARK_SPRITE_CREATE_CASCADE_COLOR | ARK_SPRITE_CREATE_CASCADE_OPACITY,
        0.5f, 0.5f, ARK_TEX_WRAP_CLAMP, 0u, 0, 0.0f, 0x0302u, 0x0303u, ARK_BLEND_EQ_ADD, 0xFFFFFFFFu,
        0.0f, 0.0f, 0u, 0u
    };

    const std::string_view tex_path =
        (asset_vfs_path && asset_vfs_path[0]) ? std::string_view(asset_vfs_path) : std::string_view("img/white.png");
    const bool container = (d.flags & ARK_SPRITE_CREATE_CONTAINER) != 0;
    const ArkNodeHandle h = container ? ui_->create_visual_tree(mod_id, parent_handle, kInvalidNodeHandle)
                                      : ui_->create_sprite(mod_id, parent_handle, tex_path, d.local_z);
    if (h == kInvalidNodeHandle) return ARK_GRAPHICS_POST_UNAVAILABLE;

    if (container && d.local_z != 0) (void)ui_->set_local_z_order(h, d.local_z);
    (void)ui_->set_anchor(h, std::isfinite(d.pivot_x) ? d.pivot_x : 0.5f,
                          std::isfinite(d.pivot_y) ? d.pivot_y : 0.5f);
    if (d.width > 0.0f && d.height > 0.0f) {
        (void)ui_->set_content_size(h, d.width, d.height);
    }
    if (d.camera_mask > 0u && d.camera_mask <= 0xFFFFu) {
        (void)ui_->set_camera_mask(h, static_cast<uint16_t>(d.camera_mask), true);
    }
    if (std::isfinite(d.global_z) && d.global_z != 0.0f) {
        (void)ui_->set_global_z_order(h, d.global_z);
    }
    const bool cascade_color = (d.flags & ARK_SPRITE_CREATE_CASCADE_COLOR) != 0u;
    const bool cascade_opacity = (d.flags & ARK_SPRITE_CREATE_CASCADE_OPACITY) != 0u;
    (void)ui_->set_cascade_color(h, cascade_color);
    (void)ui_->set_cascade_opacity(h, cascade_opacity);

    const bool flip_x = (d.flags & ARK_SPRITE_CREATE_FLIP_X) != 0u;
    const bool flip_y = (d.flags & ARK_SPRITE_CREATE_FLIP_Y) != 0u;
    if (!container && (flip_x || flip_y)) {
        (void)ui_->set_sprite_flipped(h, flip_x, flip_y);
    }

    const bool explicit_blend = desc && ((d.flags & ARK_SPRITE_CREATE_EXPLICIT_BLEND) != 0u);
    const bool has_custom_blend = explicit_blend || d.blend_src != 0u || d.blend_dst != 0u;
    const uint32_t bsrc = has_custom_blend ? d.blend_src : 0x0302u;
    const uint32_t bdst = has_custom_blend ? d.blend_dst : 0x0303u;
    if (!container) (void)ui_->set_sprite_blend_func(h, bsrc, bdst);

    uint8_t init_r = 255u, init_g = 255u, init_b = 255u;
    if (d.flags & ARK_SPRITE_CREATE_SOLID_COLOR) {
        init_r = static_cast<uint8_t>((d.solid_rgba >> 24) & 0xFFu);
        init_g = static_cast<uint8_t>((d.solid_rgba >> 16) & 0xFFu);
        init_b = static_cast<uint8_t>((d.solid_rgba >> 8) & 0xFFu);
        const uint8_t a = static_cast<uint8_t>(d.solid_rgba & 0xFFu);
        (void)ui_->set_color(h, {init_r, init_g, init_b});
        (void)ui_->set_opacity(h, a);
    }

    if (!container) {
        if (void* raw = ui_->raw_node_of(h)) apply_texture_wrap_mode(raw, d.wrap_mode);
    }

    GraphicsPostHandleRecord rec{};
    rec.handle = h;
    rec.owner_mod_id = std::string(mod_id);
    if (!container) rec.asset_vfs_path = std::string(tex_path);
    rec.wrap_mode = d.wrap_mode;
    rec.blend_src = bsrc;
    rec.blend_dst = bdst;
    rec.blend_equation = d.blend_equation != 0u ? d.blend_equation : ARK_BLEND_EQ_ADD;
    rec.color_r = init_r;
    rec.color_g = init_g;
    rec.color_b = init_b;
    rec.global_z = std::isfinite(d.global_z) ? d.global_z : 0.0f;
    rec.cascade_color = cascade_color;
    rec.flip_x = flip_x;
    rec.flip_y = flip_y;

    {
        std::lock_guard lock(mutex_);
        handles_.insert_or_assign(h, std::move(rec));
    }
    *out_handle = h;
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::destroy_node(const ArkModContext* ctx, uint64_t handle) {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "destroy_node", &mod_id); st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (handle == kInvalidNodeHandle) return ARK_GRAPHICS_POST_INVALID_ARG;

    void* tex_to_release = nullptr;
    {
        std::lock_guard lock(mutex_);
        remove_managed_draw_hook_locked(handle);
        auto it = handles_.find(handle);
        if (it != handles_.end()) {
            if (it->second.owner_mod_id != mod_id) return ARK_GRAPHICS_POST_INVALID_ARG;
            tex_to_release = it->second.owned_texture;
            handles_.erase(it);
        }
        last_bitmaps_.erase(handle);
    }
    release_native_ref(tex_to_release);
    if (!ui_ || !ui_->remove_node(handle)) {
        return ARK_GRAPHICS_POST_NOT_FOUND;
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_node_blend_func(const ArkModContext* ctx,
                                                               uint64_t handle,
                                                               uint32_t src,
                                                               uint32_t dst) {
    if (const auto st = check_write_gate(ctx, "set_node_blend_func"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    (void)ui_->set_sprite_blend_func(handle, src, dst);
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        it->second.blend_src = src;
        it->second.blend_dst = dst;
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_node_blend_equation(const ArkModContext* ctx,
                                                                   uint64_t handle,
                                                                   uint32_t equation) {
    if (const auto st = check_write_gate(ctx, "set_node_blend_equation"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (equation != ARK_BLEND_EQ_ADD && !blend_eq_supported_.load(std::memory_order_acquire)) {
        return ARK_GRAPHICS_POST_UNSUPPORTED;
    }
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        if (equation != ARK_BLEND_EQ_ADD) {
            if (!ensure_managed_draw_hook_locked(handle)) return ARK_GRAPHICS_POST_UNAVAILABLE;
        } else if (!it->second.grab_pass_enabled) {
            remove_managed_draw_hook_locked(handle);
        }
        it->second.blend_equation = equation;
        return ARK_GRAPHICS_POST_OK;
    }
    return ARK_GRAPHICS_POST_NOT_FOUND;
}

ArkGraphicsPostStatus GraphicsPostService::set_handle_color(const ArkModContext* ctx,
                                                            uint64_t handle,
                                                            uint8_t r,
                                                            uint8_t g,
                                                            uint8_t b) {
    if (const auto st = check_write_gate(ctx, "set_handle_color", nullptr, /*hot_path=*/true);
        st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (handle == kInvalidNodeHandle) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (!ui_->set_color(handle, {r, g, b})) {
        return ARK_GRAPHICS_POST_UNAVAILABLE;
    }
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        it->second.color_r = r;
        it->second.color_g = g;
        it->second.color_b = b;
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_node_grab_pass_enabled(const ArkModContext* ctx,
                                                                      uint64_t handle,
                                                                      bool enabled) {
    if (const auto st = check_write_gate(ctx, "set_node_grab_pass_enabled"); st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (handle == kInvalidNodeHandle) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (enabled && !grab_pass_supported_.load(std::memory_order_acquire)) {
        return ARK_GRAPHICS_POST_UNSUPPORTED;
    }
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        if (enabled) {
            if (!ensure_managed_draw_hook_locked(handle)) return ARK_GRAPHICS_POST_UNAVAILABLE;
        } else if (it->second.blend_equation == ARK_BLEND_EQ_ADD) {
            remove_managed_draw_hook_locked(handle);
        }
        it->second.grab_pass_enabled = enabled;
        return ARK_GRAPHICS_POST_OK;
    }
    return ARK_GRAPHICS_POST_NOT_FOUND;
}

ArkGraphicsPostStatus GraphicsPostService::set_node_order(const ArkModContext* ctx,
                                                          uint64_t handle,
                                                          int32_t local_z,
                                                          float global_z,
                                                          uint32_t camera_mask) {
    if (const auto st = check_write_gate(ctx, "set_node_order", nullptr, /*hot_path=*/true);
        st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !std::isfinite(global_z) || camera_mask == 0 || camera_mask > 0xffffu) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    // Children may have their own sorting layers and must retain their camera masks.
    if (!ui_->set_camera_mask(handle, static_cast<uint16_t>(camera_mask), false) ||
        !ui_->set_local_z_order(handle, local_z) || !ui_->set_global_z_order(handle, global_z)) {
        return ARK_GRAPHICS_POST_UNAVAILABLE;
    }
    uint64_t label = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        if (auto it = handles_.find(handle); it != handles_.end()) {
            it->second.global_z = global_z;
            label = it->second.plain_label;
            if (label && !ui_->is_valid(label)) {
                it->second.plain_label = kInvalidNodeHandle;
                label = kInvalidNodeHandle;
            }
        }
    }
    if (label && (!ui_->set_camera_mask(label, static_cast<uint16_t>(camera_mask), true) ||
                  !ui_->set_global_z_order(label, global_z))) return ARK_GRAPHICS_POST_UNAVAILABLE;
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_node_global_z(const ArkModContext* ctx,
                                                             uint64_t handle,
                                                             float global_z) {
    if (const auto st = check_write_gate(ctx, "set_node_global_z"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !std::isfinite(global_z)) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    (void)ui_->set_global_z_order(handle, global_z);
    uint64_t label = kInvalidNodeHandle;
    {
        std::lock_guard lock(mutex_);
        if (auto it = handles_.find(handle); it != handles_.end()) {
            it->second.global_z = global_z;
            label = it->second.plain_label;
            if (label && !ui_->is_valid(label)) {
                it->second.plain_label = kInvalidNodeHandle;
                label = kInvalidNodeHandle;
            }
        }
    }
    if (label) (void)ui_->set_global_z_order(label, global_z);
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_node_cascade_color(const ArkModContext* ctx,
                                                                  uint64_t handle,
                                                                  bool enabled) {
    if (const auto st = check_write_gate(ctx, "set_node_cascade_color"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    (void)ui_->set_cascade_color(handle, enabled);
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        it->second.cascade_color = enabled;
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_sprite_flipped(const ArkModContext* ctx,
                                                              uint64_t handle,
                                                              bool flip_x,
                                                              bool flip_y) {
    if (const auto st = check_write_gate(ctx, "set_sprite_flipped"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    (void)ui_->set_sprite_flipped(handle, flip_x, flip_y);
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        it->second.flip_x = flip_x;
        it->second.flip_y = flip_y;
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_sprite_texture_rect(const ArkModContext* ctx,
                                                                   uint64_t handle,
                                                                   float x,
                                                                   float y,
                                                                   float w,
                                                                   float h) {
    if (const auto st = check_write_gate(ctx, "set_sprite_texture_rect"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(w) || !std::isfinite(h) || w < 0.0f || h < 0.0f) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    return ui_->set_sprite_texture_rect(handle, x, y, w, h) ? ARK_GRAPHICS_POST_OK
                                                            : ARK_GRAPHICS_POST_UNSUPPORTED;
}

ArkGraphicsPostStatus GraphicsPostService::set_sprite_uv_transform(const ArkModContext* ctx,
                                                                   uint64_t handle,
                                                                   float off_x,
                                                                   float off_y,
                                                                   float scale_x,
                                                                   float scale_y) {
    if (const auto st = check_write_gate(ctx, "set_sprite_uv_transform", nullptr, /*hot_path=*/true);
        st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !std::isfinite(off_x) || !std::isfinite(off_y) ||
        !std::isfinite(scale_x) || !std::isfinite(scale_y)) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;

    const bool modified = off_x != 0.0f || off_y != 0.0f || scale_x != 1.0f || scale_y != 1.0f;
    if (ui_->has_native_cocos_nodes()) {
        if (!node_shader_state_addr_ || !shader_set_vec4_addr_) return ARK_GRAPHICS_POST_UNAVAILABLE;
        void* raw = ui_->raw_node_of(handle);
        if (!raw) return ARK_GRAPHICS_POST_NOT_FOUND;
        bool needs_program = false;
        {
            std::lock_guard lock(mutex_);
            auto it = handles_.find(handle);
            if (it == handles_.end() || it->second.asset_vfs_path.empty()) return ARK_GRAPHICS_POST_NOT_FOUND;
            needs_program = it->second.program_key.empty();
        }
        if (needs_program && modified) {
            if (!has_compiled_program(kUvTransformProgramKey)) {
                const auto st = compile_custom_program(ctx, kUvTransformProgramKey, kUvTransformVertSrc, kUvTransformFragSrc);
                if (st != ARK_GRAPHICS_POST_OK) return st;
            }
            const auto st = apply_program_to_handle(ctx, handle, kUvTransformProgramKey);
            if (st != ARK_GRAPHICS_POST_OK) return st;
        }
        if (modified || !needs_program) {
            void* state = reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(raw);
            if (!state) return ARK_GRAPHICS_POST_UNAVAILABLE;
            if (modified) apply_texture_wrap_mode(raw, ARK_TEX_WRAP_REPEAT);
            StackGameString u("u_arkUvTransform");
            const float v[4]{off_x, off_y, scale_x, scale_y};
            reinterpret_cast<ShaderSetVec4Fn>(shader_set_vec4_addr_)(state, u.ptr(), v);
        }
    }
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        it->second.uv_transform = {off_x, off_y, scale_x, scale_y};
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_clipping_params(const ArkModContext* ctx,
                                                               uint64_t handle,
                                                               bool inverted,
                                                               float alpha_threshold) {
    if (const auto st = check_write_gate(ctx, "set_clipping_params"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !std::isfinite(alpha_threshold) ||
        alpha_threshold < 0.0f || alpha_threshold > 1.0f) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    return ui_->set_clipping_params(handle, inverted, alpha_threshold) ? ARK_GRAPHICS_POST_OK
                                                                       : ARK_GRAPHICS_POST_UNSUPPORTED;
}

ArkGraphicsPostStatus GraphicsPostService::compile_custom_program(const ArkModContext* ctx,
                                                                  const char* key,
                                                                  const char* vert_src,
                                                                  const char* frag_src) {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "compile_custom_program", &mod_id); st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (!key || !key[0] || !frag_src || !frag_src[0]) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!track_owner(mod_id)) return ARK_GRAPHICS_POST_UNAVAILABLE;

    const std::string_view v_sv(vert_src ? vert_src : "");
    const std::string_view f_sv(frag_src);
    {
        std::function<bool(std::string_view, std::string_view)> hook;
        {
            std::lock_guard lock(mutex_);
            hook = test_program_compile_hook_;
        }
        if (hook && !hook(key, f_sv)) {
            return ARK_GRAPHICS_POST_COMPILE_FAILED;
        }
    }
    void* compiled = nullptr;
    if (ui_ && ui_->has_native_cocos_nodes()) {
        if (!shader_create_addr_ || !ref_retain_addr_ || !ref_release_addr_) return ARK_GRAPHICS_POST_UNAVAILABLE;
        compiled = compile_native_program(v_sv, f_sv);
        if (!compiled) return ARK_GRAPHICS_POST_COMPILE_FAILED;
    }

    void* prev_prog = nullptr;
    {
        std::lock_guard lock(mutex_);
        const std::string key_str(key);
        auto it = programs_.find(key_str);
        const bool exempt = core::current_owner() && core::current_owner()->budget().is_unbounded();
        if (!exempt && it == programs_.end() && programs_.size() >= kMaxCustomPrograms) {
            release_native_ref(compiled);
            return ARK_GRAPHICS_POST_LIMIT_EXCEEDED;
        }
        if (it != programs_.end() && it->second.native_program != compiled) {
            prev_prog = it->second.native_program;
        }
        programs_.insert_or_assign(key_str, CustomProgramRecord{
            std::string(mod_id),
            std::string(v_sv),
            std::string(f_sv),
            compiled,
        });
    }
    release_native_ref(prev_prog);
    return ARK_GRAPHICS_POST_OK;
}

void GraphicsPostService::replay_handle_uniforms_native(uint64_t handle,
                                                        GraphicsPostHandleRecord& rec) const {
    ++rec.uniform_replay_count;
    if (!ui_ || !ui_->has_native_cocos_nodes() || !node_shader_state_addr_) return;
    void* raw = ui_->raw_node_of(handle);
    void* state = raw ? reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(raw) : nullptr;
    if (!state) return;

    // Always initialize u_arkUvTransform on bound custom programs so sprites without a Texture
    // module never sample degenerate (0, 0, 0, 0) coordinates!
    if (shader_set_vec4_addr_) {
        StackGameString uv_name("u_arkUvTransform");
        reinterpret_cast<ShaderSetVec4Fn>(shader_set_vec4_addr_)(state, uv_name.ptr(), rec.uv_transform.data());
    }
    if (shader_set_float_addr_) {
        for (const auto& [u, v] : rec.uniform_floats) {
            StackGameString gs(u);
            reinterpret_cast<ShaderSetFloatFn>(shader_set_float_addr_)(state, gs.ptr(), v);
        }
    }
    if (shader_set_vec2_addr_) {
        for (const auto& [u, v] : rec.uniform_vec2s) {
            StackGameString gs(u);
            reinterpret_cast<ShaderSetVec2Fn>(shader_set_vec2_addr_)(state, gs.ptr(), v.data());
        }
    }
    if (shader_set_vec4_addr_) {
        for (const auto& [u, v] : rec.uniform_vec4s) {
            if (u == "u_arkUvTransform") continue;
            StackGameString gs(u);
            reinterpret_cast<ShaderSetVec4Fn>(shader_set_vec4_addr_)(state, gs.ptr(), v.data());
        }
    }
    if (shader_set_int_addr_) {
        for (const auto& [u, v] : rec.uniform_ints) {
            StackGameString gs(u);
            reinterpret_cast<ShaderSetIntFn>(shader_set_int_addr_)(state, gs.ptr(), v);
        }
    }
    if (shader_set_tex_addr_) {
        for (const auto& [u, path] : rec.uniform_textures) {
            if (void* tex = load_texture_2d(path)) {
                StackGameString gs(u);
                reinterpret_cast<ShaderSetTexFn>(shader_set_tex_addr_)(state, gs.ptr(), tex);
            }
        }
    }
}

ArkGraphicsPostStatus GraphicsPostService::apply_program_to_handle(const ArkModContext* ctx,
                                                                   uint64_t handle,
                                                                   const char* key) {
    if (const auto st = check_write_gate(ctx, "apply_program_to_handle"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !key || !key[0]) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;

    void* native_prog = nullptr;
    const uint64_t cur_gen = renderer_generation_.load(std::memory_order_acquire);
    {
        std::lock_guard lock(mutex_);
        auto pit = programs_.find(key);
        if (pit == programs_.end()) return ARK_GRAPHICS_POST_NOT_FOUND;
        native_prog = pit->second.native_program;
    }
    if (ui_->has_native_cocos_nodes()) {
        if (!native_prog || !node_shader_state_addr_) return ARK_GRAPHICS_POST_UNAVAILABLE;
        void* raw = ui_->raw_node_of(handle);
        if (!raw) return ARK_GRAPHICS_POST_NOT_FOUND;
        if (!bind_native_program(raw, native_prog)) {
            return ARK_GRAPHICS_POST_UNAVAILABLE;
        }
        if (shader_refresh_addr_) reinterpret_cast<ShaderRefreshFn>(shader_refresh_addr_)(native_prog);
    }
    {
        std::lock_guard lock(mutex_);
        if (auto hit = handles_.find(handle); hit != handles_.end()) {
            hit->second.program_key = key;
            hit->second.program_bind_generation = cur_gen;
            hit->second.uniform_vec4s["u_arkUvTransform"] = hit->second.uv_transform;
            replay_handle_uniforms_native(handle, hit->second);
        }
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_handle_uniform_float(const ArkModContext* ctx,
                                                                    uint64_t handle,
                                                                    const char* uniform_name,
                                                                    float value) {
    if (const auto st = check_write_gate(ctx, "set_handle_uniform_float"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !uniform_name || !uniform_name[0] || !std::isfinite(value)) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (ui_->has_native_cocos_nodes()) {
        if (!node_shader_state_addr_ || !shader_set_float_addr_) return ARK_GRAPHICS_POST_UNAVAILABLE;
        void* raw = ui_->raw_node_of(handle);
        void* state = raw ? reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(raw) : nullptr;
        if (!state) return ARK_GRAPHICS_POST_UNAVAILABLE;
        StackGameString u(uniform_name);
        reinterpret_cast<ShaderSetFloatFn>(shader_set_float_addr_)(state, u.ptr(), value);
    } else {
        (void)ui_->set_shader_float(handle, uniform_name, value);
    }
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        it->second.uniform_floats[uniform_name] = value;
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_handle_uniform_vec2(const ArkModContext* ctx,
                                                                   uint64_t handle,
                                                                   const char* uniform_name,
                                                                   float x,
                                                                   float y) {
    if (const auto st = check_write_gate(ctx, "set_handle_uniform_vec2"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !uniform_name || !uniform_name[0] ||
        !std::isfinite(x) || !std::isfinite(y)) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (ui_->has_native_cocos_nodes()) {
        if (!node_shader_state_addr_ || !shader_set_vec2_addr_) return ARK_GRAPHICS_POST_UNAVAILABLE;
        void* raw = ui_->raw_node_of(handle);
        void* state = raw ? reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(raw) : nullptr;
        if (!state) return ARK_GRAPHICS_POST_UNAVAILABLE;
        StackGameString u(uniform_name);
        const float v[2]{x, y};
        reinterpret_cast<ShaderSetVec2Fn>(shader_set_vec2_addr_)(state, u.ptr(), v);
    }
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        it->second.uniform_vec2s[uniform_name] = {x, y};
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_handle_uniform_vec4(const ArkModContext* ctx,
                                                                   uint64_t handle,
                                                                   const char* uniform_name,
                                                                   float x,
                                                                   float y,
                                                                   float z,
                                                                   float w) {
    if (const auto st = check_write_gate(ctx, "set_handle_uniform_vec4"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !uniform_name || !uniform_name[0] ||
        !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !std::isfinite(w)) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (ui_->has_native_cocos_nodes()) {
        if (!node_shader_state_addr_ || !shader_set_vec4_addr_) return ARK_GRAPHICS_POST_UNAVAILABLE;
        void* raw = ui_->raw_node_of(handle);
        void* state = raw ? reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(raw) : nullptr;
        if (!state) return ARK_GRAPHICS_POST_UNAVAILABLE;
        StackGameString u(uniform_name);
        const float v[4]{x, y, z, w};
        reinterpret_cast<ShaderSetVec4Fn>(shader_set_vec4_addr_)(state, u.ptr(), v);
    }
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        if (std::string_view(uniform_name) == "u_arkUvTransform") {
            it->second.uv_transform = {x, y, z, w};
        }
        it->second.uniform_vec4s[uniform_name] = {x, y, z, w};
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_handle_uniform_int(const ArkModContext* ctx,
                                                                  uint64_t handle,
                                                                  const char* uniform_name,
                                                                  int32_t value) {
    if (const auto st = check_write_gate(ctx, "set_handle_uniform_int"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !uniform_name || !uniform_name[0]) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (ui_->has_native_cocos_nodes()) {
        if (!node_shader_state_addr_ || !shader_set_int_addr_) return ARK_GRAPHICS_POST_UNAVAILABLE;
        void* raw = ui_->raw_node_of(handle);
        void* state = raw ? reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(raw) : nullptr;
        if (!state) return ARK_GRAPHICS_POST_UNAVAILABLE;
        StackGameString u(uniform_name);
        reinterpret_cast<ShaderSetIntFn>(shader_set_int_addr_)(state, u.ptr(), value);
    }
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        it->second.uniform_ints[uniform_name] = value;
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::set_handle_uniform_texture(const ArkModContext* ctx,
                                                                      uint64_t handle,
                                                                      const char* uniform_name,
                                                                      const char* vfs_path) {
    if (const auto st = check_write_gate(ctx, "set_handle_uniform_texture"); st != ARK_GRAPHICS_POST_OK) return st;
    if (handle == kInvalidNodeHandle || !uniform_name || !uniform_name[0] || !vfs_path || !vfs_path[0]) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (ui_->has_native_cocos_nodes()) {
        if (!node_shader_state_addr_ || !shader_set_tex_addr_) return ARK_GRAPHICS_POST_UNAVAILABLE;
        void* tex = load_texture_2d(vfs_path);
        if (!tex) return ARK_GRAPHICS_POST_NOT_FOUND;
        void* raw = ui_->raw_node_of(handle);
        void* state = raw ? reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(raw) : nullptr;
        if (!state) return ARK_GRAPHICS_POST_UNAVAILABLE;
        StackGameString u(uniform_name);
        reinterpret_cast<ShaderSetTexFn>(shader_set_tex_addr_)(state, u.ptr(), tex);
    }
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        it->second.uniform_textures[uniform_name] = vfs_path;
    }
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::rasterize_rich_text_to_sprite(const ArkModContext* ctx,
                                                                         uint64_t handle,
                                                                         const ArkRichTextDesc* desc,
                                                                         uint32_t* out_pixel_w,
                                                                         uint32_t* out_pixel_h) {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "rasterize_rich_text_to_sprite", &mod_id, /*hot_path=*/true);
        st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (handle == kInvalidNodeHandle || !desc || desc->struct_size != sizeof(ArkRichTextDesc)) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    if (!ui_ || !ui_->is_valid(handle)) return ARK_GRAPHICS_POST_NOT_FOUND;

    // Never display the deterministic host-only hash glyphs on a real device.
    // The extension supplies bounded plain UTF-8 in an empty, owned Node.
    if (ui_->has_native_cocos_nodes() && !platform_rasterizer_ready_.load(std::memory_order_acquire)) {
        if ((!desc->text_utf8 && desc->text_len) || !std::isfinite(desc->font_size) ||
            !std::isfinite(desc->max_width) || !std::isfinite(desc->max_height)) {
            return ARK_GRAPHICS_POST_INVALID_ARG;
        }
        if (desc->flags & ARK_RICH_TEXT_FLAG_PARSE_TMP) return ARK_GRAPHICS_POST_UNAVAILABLE;
        uint64_t label = kInvalidNodeHandle;
        float global_z = 0;
        // Match the requested typeface in a private asset namespace. Keep
        // atlas sizes discrete so animated sizing reuses the glyph cache.
        std::string_view face = desc->font_vfs_path ? desc->font_vfs_path : "";
        if (!face.ends_with(".ttf") && !face.ends_with(".otf")) {
            face = {};
        }
        const float size = std::clamp(desc->font_size, 4.0f, 256.0f);
        const float raster_size = size <= 16.0f ? 48.0f : size <= 32.0f ? 96.0f : 192.0f;
        bool font_ready = false;
        {
            std::lock_guard lock(mutex_);
            const auto it = handles_.find(handle);
            if (it == handles_.end() || it->second.owner_mod_id != mod_id ||
                !it->second.asset_vfs_path.empty()) return ARK_GRAPHICS_POST_UNAVAILABLE;
            label = it->second.plain_label;
            global_z = it->second.global_z;
            font_ready = it->second.plain_raster_size == raster_size && it->second.plain_font == face;
        }
        const std::string_view text(desc->text_utf8 ? desc->text_utf8 : "", desc->text_len);
        const bool create = !label || !ui_->is_valid(label);
        if (text.empty()) {
            const float w = std::clamp(desc->max_width, 1.0f, 16384.0f);
            const float h = std::clamp(desc->max_height, 1.0f, 16384.0f);
            if (!ui_->set_content_size(handle, w, h) || (!create && !ui_->set_visible(label, false)))
                return ARK_GRAPHICS_POST_UNAVAILABLE;
            if (out_pixel_w) *out_pixel_w = static_cast<uint32_t>(w);
            if (out_pixel_h) *out_pixel_h = static_cast<uint32_t>(h);
            return ARK_GRAPHICS_POST_OK;
        }
        if (create) label = ui_->create_label(mod_id, handle, text, 1.0f, 0);
        if (!label) return ARK_GRAPHICS_POST_UNAVAILABLE;
        const bool sized = !face.empty() && ((!create && font_ready) || ui_->set_font(label, face, raster_size));
        const float scale = size / (sized ? raster_size : 24.0f);
        if (!ui_->set_text(label, text)) {
            if (create) (void)ui_->remove_node(label);
            return ARK_GRAPHICS_POST_UNAVAILABLE;
        }
        float w = std::clamp(desc->max_width, 1.0f, 16384.0f);
        float h = std::clamp(desc->max_height, 1.0f, 16384.0f);
        if (desc->flags & ARK_RICH_TEXT_FLAG_INTRINSIC_SIZE) {
            if (const auto box = ui_->get_content_size(label); box && box->x > 0 && box->y > 0) {
                w = std::clamp(box->x * scale, 1.0f, 16384.0f);
                h = std::clamp(box->y * scale, 1.0f, 16384.0f);
            }
        }
        const float ax = desc->h_align == ARK_RICH_TEXT_ALIGN_RIGHT ? 1.0f :
                         desc->h_align == ARK_RICH_TEXT_ALIGN_CENTER ? 0.5f : 0.0f;
        const float ay = desc->v_align == ARK_RICH_TEXT_VALIGN_TOP ? 1.0f :
                         desc->v_align == ARK_RICH_TEXT_VALIGN_MIDDLE ? 0.5f : 0.0f;
        const uint32_t color = desc->base_rgba;
        const auto camera_mask = ui_->get_camera_mask(handle).value_or(1u);
        bool ok = ui_->set_visible(label, true) && ui_->set_content_size(handle, w, h) &&
                  ui_->set_scale(label, scale, scale) && ui_->set_anchor(label, ax, ay) &&
                  ui_->set_position(label, ax*w, ay*h) && ui_->set_global_z_order(label, global_z) &&
                  ui_->set_camera_mask(label, camera_mask, true) &&
                  ui_->set_opacity(label, static_cast<uint8_t>(color)) &&
                  ui_->set_color(label, {static_cast<uint8_t>(color >> 24), static_cast<uint8_t>(color >> 16),
                                         static_cast<uint8_t>(color >> 8)});
        if (ok) {
            std::lock_guard lock(mutex_);
            const auto it = handles_.find(handle);
            ok = it != handles_.end() && it->second.owner_mod_id == mod_id;
            if (ok) {
                it->second.plain_label = label;
                it->second.plain_raster_size = sized ? raster_size : 0.0f;
                it->second.plain_font = face;
            }
        }
        if (!ok) {
            if (create) (void)ui_->remove_node(label);
            return ARK_GRAPHICS_POST_UNAVAILABLE;
        }
        if (out_pixel_w) *out_pixel_w = static_cast<uint32_t>(w);
        if (out_pixel_h) *out_pixel_h = static_cast<uint32_t>(h);
        return ARK_GRAPHICS_POST_OK;
    }

    const uint64_t cur_gen = renderer_generation_.load(std::memory_order_acquire);
    std::shared_ptr<IRichTextRasterizer> raster;
    std::function<bool(uint64_t, const RichTextBitmap&)> upload_hook;
    uint32_t wrap_mode = ARK_TEX_WRAP_CLAMP;
    bool need_reupload_cached = false;
    RichTextBitmap cached_bmp;
    {
        std::lock_guard lock(mutex_);
        upload_hook = test_text_upload_hook_;
        if (auto it = handles_.find(handle); it != handles_.end()) {
            if (it->second.has_text_revision && it->second.last_text_revision == desc->text_revision &&
                it->second.text_max_width == desc->max_width && it->second.text_max_height == desc->max_height) {
                if (it->second.text_upload_generation == cur_gen) {
                    // Pure fast path: same text_revision AND already uploaded on current renderer generation!
                    if (out_pixel_w) *out_pixel_w = it->second.last_text_pixel_w;
                    if (out_pixel_h) *out_pixel_h = it->second.last_text_pixel_h;
                    return ARK_GRAPHICS_POST_OK;
                }
                if (auto bit = last_bitmaps_.find(handle); bit != last_bitmaps_.end() &&
                    bit->second.width > 0 && bit->second.height > 0 && !bit->second.rgba.empty()) {
                    need_reupload_cached = true;
                    cached_bmp = bit->second;
                }
            }
            wrap_mode = it->second.wrap_mode;
        }
        raster = rasterizer_;
    }

    auto upload_and_attach_bitmap = [&](const RichTextBitmap& bmp, void*& out_new_tex) -> bool {
        out_new_tex = nullptr;
        if (upload_hook && !upload_hook(handle, bmp)) {
            return false;
        }
        if (ui_->has_native_cocos_nodes()) {
            void* raw = ui_->raw_node_of(handle);
            if (!raw || !ref_release_addr_) return false;
            auto vt = reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(raw));
            if (!vt || (vt != sprite_vt_ && vt != deformable_sprite_vt_)) return false;
            out_new_tex = upload_rgba_texture(bmp, wrap_mode);
            if (!out_new_tex) return false;
            const bindings::CocosSpriteView sv(raw, bindings_.get());
            sv.set_texture_vcall(out_new_tex);
            if (sv.get_texture_vcall() != out_new_tex) {
                release_native_ref(out_new_tex);
                out_new_tex = nullptr;
                return false;
            }
            sv.set_texture_rect_vcall({0.0f, 0.0f, static_cast<float>(bmp.width), static_cast<float>(bmp.height)});
        }
        (void)ui_->set_content_size(handle, static_cast<float>(bmp.width), static_cast<float>(bmp.height));
        return true;
    };

    // Renderer recreated with unchanged text_revision: re-upload cached bitmap directly (0 re-rasterizations!)
    if (need_reupload_cached) {
        void* new_tex = nullptr;
        if (!upload_and_attach_bitmap(cached_bmp, new_tex)) {
            return ARK_GRAPHICS_POST_UNAVAILABLE;
        }
        void* old_tex = nullptr;
        {
            std::lock_guard lock(mutex_);
            if (auto it = handles_.find(handle); it != handles_.end()) {
                old_tex = it->second.owned_texture;
                it->second.owned_texture = new_tex;
                it->second.text_upload_generation = cur_gen;
                ++it->second.text_upload_count;
                if (out_pixel_w) *out_pixel_w = it->second.last_text_pixel_w;
                if (out_pixel_h) *out_pixel_h = it->second.last_text_pixel_h;
            }
        }
        release_native_ref(old_tex);
        return ARK_GRAPHICS_POST_OK;
    }

    if (!raster) return ARK_GRAPHICS_POST_UNAVAILABLE;

    RichTextBitmap bmp;
    if (!raster->rasterize(*desc, bmp) || bmp.width == 0 || bmp.height == 0) {
        return ARK_GRAPHICS_POST_UNAVAILABLE;
    }

    void* new_tex = nullptr;
    if (!upload_and_attach_bitmap(bmp, new_tex)) {
        // Cache bitmap so retry after transient GPU failure avoids redundant rasterization,
        // while keeping text_upload_generation behind cur_gen so caller retries fail-closed!
        std::lock_guard lock(mutex_);
        auto& rec = handles_[handle];
        if (rec.handle == kInvalidNodeHandle) {
            rec.handle = handle;
            rec.owner_mod_id = std::string(mod_id);
        }
        rec.has_text_revision = true;
        rec.last_text_revision = desc->text_revision;
        rec.text_max_width = desc->max_width;
        rec.text_max_height = desc->max_height;
        rec.text_upload_generation = 0;
        rec.last_text_pixel_w = bmp.width;
        rec.last_text_pixel_h = bmp.height;
        ++rec.text_rasterize_count;
        last_bitmaps_.insert_or_assign(handle, std::move(bmp));
        total_text_rasterizations_.fetch_add(1u, std::memory_order_release);
        return ARK_GRAPHICS_POST_UNAVAILABLE;
    }

    const uint32_t out_w = bmp.width;
    const uint32_t out_h = bmp.height;
    void* old_tex = nullptr;
    {
        std::lock_guard lock(mutex_);
        auto& rec = handles_[handle];
        if (rec.handle == kInvalidNodeHandle) {
            rec.handle = handle;
            rec.owner_mod_id = std::string(mod_id);
        }
        old_tex = rec.owned_texture;
        rec.owned_texture = new_tex;
        rec.has_text_revision = true;
        rec.last_text_revision = desc->text_revision;
        rec.text_max_width = desc->max_width;
        rec.text_max_height = desc->max_height;
        rec.text_upload_generation = cur_gen;
        ++rec.text_upload_count;
        rec.last_text_pixel_w = out_w;
        rec.last_text_pixel_h = out_h;
        ++rec.text_rasterize_count;
        last_bitmaps_.insert_or_assign(handle, std::move(bmp));
    }
    release_native_ref(old_tex);
    total_text_rasterizations_.fetch_add(1u, std::memory_order_release);

    if (out_pixel_w) *out_pixel_w = out_w;
    if (out_pixel_h) *out_pixel_h = out_h;
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::register_renderer_recreated_callback(const ArkModContext* ctx,
                                                                                ArkRendererRecreatedFn cb,
                                                                                void* user_data,
                                                                                uint64_t* out_token) {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "register_renderer_recreated_callback", &mod_id);
        st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (!cb || !out_token) return ARK_GRAPHICS_POST_INVALID_ARG;
    if (!track_owner(mod_id)) return ARK_GRAPHICS_POST_UNAVAILABLE;

    {
        std::lock_guard lock(mutex_);
        const uint64_t tok = next_callback_token_++;
        renderer_callbacks_.push_back({tok, std::string(mod_id), cb, user_data, core::current_owner()});
        *out_token = tok;
    }
    install_native_renderer_listener();
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::unregister_renderer_recreated_callback(const ArkModContext* ctx,
                                                                                  uint64_t token) {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "unregister_renderer_recreated_callback", &mod_id);
        st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (token == 0) return ARK_GRAPHICS_POST_INVALID_ARG;
    std::lock_guard lock(mutex_);
    const size_t before = renderer_callbacks_.size();
    std::erase_if(renderer_callbacks_, [&](const RendererCallbackRecord& r) {
        return r.token == token && r.owner_mod_id == mod_id;
    });
    return renderer_callbacks_.size() != before ? ARK_GRAPHICS_POST_OK : ARK_GRAPHICS_POST_NOT_FOUND;
}

void GraphicsPostService::release_gpu_resources_for_slot(PostPassGpuState& gpu,
                                                         bool context_lost) const noexcept {
    if (!context_lost && gpu.gl_loaded) {
        const auto& gl = gpu.gl;
        for (auto* f : {&gpu.depth, &gpu.flow, &gpu.temporal})
            if (f->program) gl.DeleteProgram(f->program);
        for (auto* t : {&gpu.filtered, &gpu.velocity, &gpu.previous, &gpu.integrated, &gpu.depth_copy})
            if (t->texture) gl.DeleteTextures(1, &t->texture);
        if (gpu.depth_fbo) gl.DeleteFramebuffers(1, &gpu.depth_fbo);
        if (gpu.comp_prog) gl.DeleteProgram(gpu.comp_prog);
        if (gpu.bloom_prog) gl.DeleteProgram(gpu.bloom_prog);
        if (gpu.vbo) gl.DeleteBuffers(1, &gpu.vbo);
        if (gpu.fbo) gl.DeleteFramebuffers(1, &gpu.fbo);
        if (gpu.scene_tex) gl.DeleteTextures(1, &gpu.scene_tex);
        for (uint32_t i = 0; i < kBloomLevels; ++i) {
            if (gpu.bloom_down[i]) gl.DeleteTextures(1, &gpu.bloom_down[i]);
            if (gpu.bloom_up[i]) gl.DeleteTextures(1, &gpu.bloom_up[i]);
        }
    }
    gpu.depth.program = gpu.flow.program = gpu.temporal.program = 0;
    gpu.filtered = gpu.velocity = gpu.previous = gpu.integrated = gpu.depth_copy = {};
    gpu.depth_fbo = gpu.depth_format = 0;
    gpu.history_valid = false;
    gpu.initialized = false;
    gpu.failed = false;
    gpu.context_lost = context_lost;
    gpu.vbo = 0;
    gpu.fbo = 0;
    gpu.comp_prog = 0;
    gpu.bloom_prog = 0;
    gpu.scene_tex = 0;
    gpu.scene_w = 0;
    gpu.scene_h = 0;
    gpu.bloom_down.fill(0);
    gpu.bloom_up.fill(0);
    gpu.bloom_down_w.fill(0);
    gpu.bloom_down_h.fill(0);
    gpu.bloom_up_w.fill(0);
    gpu.bloom_up_h.fill(0);
    gpu.bloom_levels_last = 0;
}

void GraphicsPostService::destroy_post_pass_slot_locked(PostPassSlot& slot,
                                                        bool context_lost,
                                                        std::vector<uint64_t>& out_nodes_to_remove) {
    release_gpu_resources_for_slot(slot.gpu, context_lost);
    if (slot.marker_raw_node && slot.marker_orig_vtable && ui_ && ui_->raw_node_of(slot.marker_handle) == slot.marker_raw_node) {
        *reinterpret_cast<void***>(slot.marker_raw_node) = slot.marker_orig_vtable;
    }
    if (slot.marker_handle != kInvalidNodeHandle) {
        out_nodes_to_remove.push_back(slot.marker_handle);
    }
    slot.marker_raw_node = nullptr;
    slot.marker_orig_vtable = nullptr;
    slot.shadow_vtable_storage.clear();
    slot.marker_handle = kInvalidNodeHandle;
    slot.scene_handle = kInvalidNodeHandle;
    slot.active = false;
    slot.pass_id = 0;
    slot.owner_mod_id.clear();
}

bool GraphicsPostService::ensure_post_gpu_initialized(PostPassGpuState& gpu) const noexcept {
    if (gpu.initialized) return true;
    if (gpu.failed) return false;
    if (!gpu.gl_loaded) {
        const char* missing = nullptr;
        if (!gpu.gl.load(gl_proc_loader_, &missing)) {
            gpu.failed = true;
            if (logger_) {
                std::string msg = "Post-processing GLES2 proc load failed (missing: ";
                msg += (missing ? missing : "unknown");
                msg += ")";
                logger_->log(ARK_LOG_ERROR, "GraphicsPost", msg);
            }
            return false;
        }
        gpu.gl_loaded = true;
    }
    const auto& gl = gpu.gl;
    char comp_err[512]{};
    char bloom_err[512]{};
    gpu.comp_prog = link_gl_program(gl, kPostQuadVertSrc, kPostCompositeFragSrc, comp_err, sizeof(comp_err));
    gpu.bloom_prog = link_gl_program(gl, kPostQuadVertSrc, kPostBloomFragSrc, bloom_err, sizeof(bloom_err));
    if (!gpu.comp_prog || !gpu.bloom_prog) {
        if (logger_) {
            if (!gpu.comp_prog) {
                std::string msg = "Post-processing composite shader link failed: ";
                msg += comp_err[0] ? comp_err : "<no info log>";
                logger_->log(ARK_LOG_ERROR, "GraphicsPost", msg);
            }
            if (!gpu.bloom_prog) {
                std::string msg = "Post-processing bloom shader link failed: ";
                msg += bloom_err[0] ? bloom_err : "<no info log>";
                logger_->log(ARK_LOG_ERROR, "GraphicsPost", msg);
            }
        }
        release_gpu_resources_for_slot(gpu, /*context_lost=*/false);
        gpu.failed = true;
        return false;
    }
    gl.GenBuffers(1, &gpu.vbo);
    gl.GenFramebuffers(1, &gpu.fbo);
    if (!gpu.vbo || !gpu.fbo) {
        if (logger_) {
            logger_->log(ARK_LOG_ERROR, "GraphicsPost", "Post-processing VBO/FBO allocation failed");
        }
        release_gpu_resources_for_slot(gpu, /*context_lost=*/false);
        gpu.failed = true;
        return false;
    }
    static constexpr float kQuadVerts[16] = {
        -1.0f, -1.0f, 0.0f, 0.0f,
         1.0f, -1.0f, 1.0f, 0.0f,
        -1.0f,  1.0f, 0.0f, 1.0f,
         1.0f,  1.0f, 1.0f, 1.0f,
    };
    GlInt prev_vbo = 0;
    gl.GetIntegerv(kGlArrayBufferBinding, &prev_vbo);
    gl.BindBuffer(kGlArrayBuffer, gpu.vbo);
    gl.BufferData(kGlArrayBuffer, static_cast<GlSizeiptr>(sizeof(kQuadVerts)), kQuadVerts, kGlStaticDraw);
    gl.BindBuffer(kGlArrayBuffer, static_cast<GlUint>(prev_vbo));

    const auto* version = gl.GetString ? reinterpret_cast<const char*>(gl.GetString(kGlVersion)) : nullptr;
    gpu.separate_targets = version && std::strstr(version, "OpenGL ES 3.");
    gpu.a_comp_pos = gl.GetAttribLocation(gpu.comp_prog, "a_position");
    gpu.a_comp_uv = gl.GetAttribLocation(gpu.comp_prog, "a_texCoord");
    if (gpu.a_comp_pos < 0) gpu.a_comp_pos = 0;
    if (gpu.a_comp_uv < 0) gpu.a_comp_uv = 1;
    gpu.a_bloom_pos = gl.GetAttribLocation(gpu.bloom_prog, "a_position");
    gpu.a_bloom_uv = gl.GetAttribLocation(gpu.bloom_prog, "a_texCoord");
    if (gpu.a_bloom_pos < 0) gpu.a_bloom_pos = 0;
    if (gpu.a_bloom_uv < 0) gpu.a_bloom_uv = 1;

    gpu.u_comp_effects = gl.GetUniformLocation(gpu.comp_prog, "u_effects");
    gpu.u_comp_lens = gl.GetUniformLocation(gpu.comp_prog, "u_lens");
    gpu.u_comp_vignette = gl.GetUniformLocation(gpu.comp_prog, "u_vignette");
    gpu.u_comp_chroma = gl.GetUniformLocation(gpu.comp_prog, "u_chroma");
    gpu.u_comp_grain = gl.GetUniformLocation(gpu.comp_prog, "u_grain");
    gpu.u_comp_grain_int = gl.GetUniformLocation(gpu.comp_prog, "u_grainInt");
    gpu.u_comp_bloom = gl.GetUniformLocation(gpu.comp_prog, "u_bloom");
    gpu.u_comp_grade = gl.GetUniformLocation(gpu.comp_prog, "u_grade");
    gpu.u_comp_viewport = gl.GetUniformLocation(gpu.comp_prog, "u_viewport");
    gpu.u_comp_scene_size = gl.GetUniformLocation(gpu.comp_prog, "u_sceneSize");
    gpu.u_comp_bloom_size = gl.GetUniformLocation(gpu.comp_prog, "u_bloomSize");
    gpu.u_comp_exposure = gl.GetUniformLocation(gpu.comp_prog, "u_exposure");
    gpu.u_comp_scene_tex = gl.GetUniformLocation(gpu.comp_prog, "u_sceneTex");
    gpu.u_comp_bloom_tex = gl.GetUniformLocation(gpu.comp_prog, "u_bloomTex");

    gpu.u_bloom_mode = gl.GetUniformLocation(gpu.bloom_prog, "u_mode");
    gpu.u_bloom_thresh = gl.GetUniformLocation(gpu.bloom_prog, "u_thresh");
    gpu.u_bloom_params = gl.GetUniformLocation(gpu.bloom_prog, "u_params");
    gpu.u_bloom_src_size = gl.GetUniformLocation(gpu.bloom_prog, "u_srcSize");
    gpu.u_bloom_src_tex = gl.GetUniformLocation(gpu.bloom_prog, "u_srcTex");
    gpu.u_bloom_lrg_tex = gl.GetUniformLocation(gpu.bloom_prog, "u_lrgTex");

    for (auto* f : {&gpu.depth, &gpu.flow, &gpu.temporal}) {
        if (f->source.empty()) continue;
        char diagnostic[512]{};
        f->program = link_gl_program(gl, kPostQuadVertSrc, f->source.c_str(), diagnostic, sizeof(diagnostic));
        if (!f->program) {
            log(ARK_LOG_WARN, std::string("Optional framebuffer filter unavailable: ") + diagnostic);
            continue;
        }
        f->pos = gl.GetAttribLocation(f->program, "a_position");
        f->uv = gl.GetAttribLocation(f->program, "a_texCoord");
        f->image = gl.GetUniformLocation(f->program, "u_source");
        f->aux = gl.GetUniformLocation(f->program, "u_aux");
        f->has_aux = gl.GetUniformLocation(f->program, "u_hasAux");
        f->viewport = gl.GetUniformLocation(f->program, "u_viewport");
        f->params = gl.GetUniformLocation(f->program, "u_params");
    }
    gpu.context_lost = false;
    gpu.initialized = true;
    return true;
}

// ES3 can blit a matching single-sample depth attachment into a texture.
// A backend without a compatible attachment supplies an absent auxiliary input.
uint32_t GraphicsPostService::copy_depth_attachment(PostPassGpuState& gpu, int32_t source,
                                                     const int32_t* vp) const noexcept {
    const auto& gl = gpu.gl;
    if (!gpu.separate_targets || !gl.BlitFramebuffer) return 0;
    GlInt depth = 0, stencil = 0, samples = 0;
    gl.GetIntegerv(0x0D56u, &depth);   // DEPTH_BITS
    gl.GetIntegerv(0x0D57u, &stencil); // STENCIL_BITS
    gl.GetIntegerv(0x80A9u, &samples); // SAMPLES
    if ((depth != 16 && depth != 24) || samples > 1) return 0;
    const bool packed = depth == 24 && stencil == 8;
    const GlEnum internal = packed ? 0x88F0u : depth == 16 ? 0x81A5u : 0x81A6u;
    const GlEnum type = packed ? 0x84FAu : depth == 16 ? 0x1403u : 0x1405u;
    auto& t = gpu.depth_copy;
    if (!gpu.depth_fbo) gl.GenFramebuffers(1, &gpu.depth_fbo);
    if (!t.texture) gl.GenTextures(1, &t.texture);
    if (!gpu.depth_fbo || !t.texture) return 0;
    if (t.width != vp[2] || t.height != vp[3] || internal != gpu.depth_format) {
        gl.BindTexture(kGlTexture2D, t.texture);
        gl.TexParameteri(kGlTexture2D, kGlTextureMinFilter, kGlNearest);
        gl.TexParameteri(kGlTexture2D, kGlTextureMagFilter, kGlNearest);
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapS, kGlClampToEdge);
        gl.TexParameteri(kGlTexture2D, kGlTextureWrapT, kGlClampToEdge);
        gl.TexImage2D(kGlTexture2D, 0, internal, vp[2], vp[3], 0,
                      packed ? 0x84F9u : 0x1902u, type, nullptr);
        t.width = vp[2];
        t.height = vp[3];
        gpu.depth_format = internal;
    }
    constexpr GlEnum draw = 0x8CA9u, read = 0x8CA8u;
    gl.BindFramebuffer(draw, gpu.depth_fbo);
    gl.FramebufferTexture2D(draw, 0x8D00u, kGlTexture2D, t.texture, 0);
    if (gl.CheckFramebufferStatus(draw) != kGlFramebufferComplete) return 0;
    gl.BindFramebuffer(read, source);
    gl.BlitFramebuffer(vp[0], vp[1], vp[0]+vp[2], vp[1]+vp[3],
                       0, 0, vp[2], vp[3], 0x0100u, kGlNearest);
    return t.texture;
}

bool GraphicsPostService::run_post_gpu_pass(PostPassSlot& slot) noexcept {
    auto& gpu = slot.gpu;
    if (!ensure_post_gpu_initialized(gpu)) return false;
    const auto& gl = gpu.gl;

    // 1. Save complete GLES 2.0 state before touching any binding or toggle.
    GlInt prev_fbo = 0;
    GlInt prev_vp[4]{0, 0, 0, 0};
    GlInt prev_prog = 0;
    GlInt prev_active_tex = static_cast<GlInt>(kGlTexture0);
    GlInt prev_tex0 = 0;
    GlInt prev_tex1 = 0;
    GlInt prev_vbo = 0;
    GlInt prev_vao = 0;
    GlBoolean prev_color_mask[4]{kGlTrue, kGlTrue, kGlTrue, kGlTrue};
    gl.GetIntegerv(kGlViewport, prev_vp);
    const int32_t w = prev_vp[2];
    const int32_t h = prev_vp[3];
    if (w <= 0 || h <= 0 || w > kMaxPostViewportDim || h > kMaxPostViewportDim) {
        return false;
    }
    gl.GetIntegerv(kGlFramebufferBinding, &prev_fbo);
    GlInt prev_read = prev_fbo;
    if (gpu.separate_targets) {
        gl.GetIntegerv(0x8CAAu, &prev_read);
        if (prev_read != prev_fbo) gl.BindFramebuffer(0x8CA8u, prev_fbo);
    }
    gl.GetIntegerv(kGlCurrentProgram, &prev_prog);
    gl.GetIntegerv(kGlActiveTexture, &prev_active_tex);
    gl.GetIntegerv(kGlArrayBufferBinding, &prev_vbo);
    gl.GetBooleanv(kGlColorWritemask, prev_color_mask);
    if (gl.BindVertexArray) {
        gl.GetIntegerv(kGlVertexArrayBinding, &prev_vao);
        if (prev_vao != 0) gl.BindVertexArray(0);
    }

    const bool prev_blend = gl.IsEnabled(kGlBlend) != 0;
    const bool prev_scissor = gl.IsEnabled(kGlScissorTest) != 0;
    const bool prev_depth = gl.IsEnabled(kGlDepthTest) != 0;
    const bool prev_cull = gl.IsEnabled(kGlCullFace) != 0;

    gl.ActiveTexture(kGlTexture0);
    gl.GetIntegerv(kGlTextureBinding2D, &prev_tex0);
    gl.ActiveTexture(kGlTexture1);
    gl.GetIntegerv(kGlTextureBinding2D, &prev_tex1);

    // glVertexAttribPointer captures the VBO *at definition time*. Restoring
    // just ARRAY_BUFFER and the enable mask leaves Cocos reading our quad.
    struct Attrib {
        GlUint index;
        GlInt enabled, buffer, size, type, normalized, stride;
        void* pointer;
    };
    std::array<Attrib, 10> saved{};
    size_t count = 0;
    for (GlInt loc : {gpu.a_comp_pos, gpu.a_comp_uv, gpu.a_bloom_pos, gpu.a_bloom_uv,
                      gpu.depth.pos, gpu.depth.uv, gpu.flow.pos, gpu.flow.uv, gpu.temporal.pos, gpu.temporal.uv}) {
        if (loc < 0) continue;
        const auto idx = static_cast<GlUint>(loc);
        if (std::any_of(saved.begin(), saved.begin() + count,
                        [idx](const Attrib& a) { return a.index == idx; })) continue;
        Attrib& a = saved[count++];
        a.index = idx;
        gl.GetVertexAttribiv(idx, kGlVertexAttribArrayEnabled, &a.enabled);
        gl.GetVertexAttribiv(idx, kGlAttribBuffer, &a.buffer);
        gl.GetVertexAttribiv(idx, kGlAttribSize, &a.size);
        gl.GetVertexAttribiv(idx, kGlAttribType, &a.type);
        gl.GetVertexAttribiv(idx, kGlAttribNormalized, &a.normalized);
        gl.GetVertexAttribiv(idx, kGlAttribStride, &a.stride);
        gl.GetVertexAttribPointerv(idx, kGlAttribPointer, &a.pointer);
    }

    auto restore_gl_state = [&]() noexcept {
        for (size_t i = 0; i < count; ++i) {
            const auto& a = saved[i];
            gl.BindBuffer(kGlArrayBuffer, static_cast<GlUint>(a.buffer));
            if (a.size >= 1 && a.size <= 4 && a.type != 0) {
                gl.VertexAttribPointer(a.index, a.size, static_cast<GlEnum>(a.type),
                                       static_cast<GlBoolean>(a.normalized), a.stride, a.pointer);
            }
            if (a.enabled) gl.EnableVertexAttribArray(a.index);
            else gl.DisableVertexAttribArray(a.index);
        }
        gl.BindBuffer(kGlArrayBuffer, static_cast<GlUint>(prev_vbo));
        if (gl.BindVertexArray && prev_vao != 0) {
            gl.BindVertexArray(static_cast<GlUint>(prev_vao));
        }
        gl.ActiveTexture(kGlTexture1);
        gl.BindTexture(kGlTexture2D, static_cast<GlUint>(prev_tex1));
        gl.ActiveTexture(kGlTexture0);
        gl.BindTexture(kGlTexture2D, static_cast<GlUint>(prev_tex0));
        gl.ActiveTexture(static_cast<GlEnum>(prev_active_tex));
        gl.UseProgram(static_cast<GlUint>(prev_prog));
        gl.BindFramebuffer(kGlFramebuffer, static_cast<GlUint>(prev_fbo));
        if (gpu.separate_targets && prev_read != prev_fbo) gl.BindFramebuffer(0x8CA8u, prev_read);
        gl.Viewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
        gl.ColorMask(prev_color_mask[0], prev_color_mask[1], prev_color_mask[2], prev_color_mask[3]);
        if (prev_blend) gl.Enable(kGlBlend); else gl.Disable(kGlBlend);
        if (prev_scissor) gl.Enable(kGlScissorTest); else gl.Disable(kGlScissorTest);
        if (prev_depth) gl.Enable(kGlDepthTest); else gl.Disable(kGlDepthTest);
        if (prev_cull) gl.Enable(kGlCullFace); else gl.Disable(kGlCullFace);
    };

    // Prepare clean post-process raster state
    gl.Disable(kGlBlend);
    gl.Disable(kGlScissorTest);
    gl.Disable(kGlDepthTest);
    gl.Disable(kGlCullFace);
    gl.ColorMask(kGlTrue, kGlTrue, kGlTrue, kGlTrue);

    // 2. Capture scene color buffer into reused sceneTex (0 texture allocations after first frame)
    gl.ActiveTexture(kGlTexture0);
    if (!ensure_gl_rgba_texture(gl, gpu.scene_tex, gpu.scene_w, gpu.scene_h, w, h)) {
        restore_gl_state();
        return false;
    }
    gl.BindTexture(kGlTexture2D, gpu.scene_tex);
    gl.CopyTexSubImage2D(kGlTexture2D, 0, 0, 0, prev_vp[0], prev_vp[1], w, h);

    // Bind fullscreen quad VBO
    gl.BindBuffer(kGlArrayBuffer, gpu.vbo);
    auto bind_quad_attribs = [&](GlInt pos_loc, GlInt uv_loc) noexcept {
        gl.EnableVertexAttribArray(static_cast<GlUint>(pos_loc));
        gl.VertexAttribPointer(static_cast<GlUint>(pos_loc), 2, kGlFloat, kGlFalse,
                               static_cast<GlSizei>(4u * sizeof(float)), reinterpret_cast<const void*>(0));
        gl.EnableVertexAttribArray(static_cast<GlUint>(uv_loc));
        gl.VertexAttribPointer(static_cast<GlUint>(uv_loc), 2, kGlFloat, kGlFalse,
                               static_cast<GlSizei>(4u * sizeof(float)),
                               reinterpret_cast<const void*>(2u * sizeof(float)));
    };

    const ArkPostProcessState& st = slot.state;
    const uint32_t eff_mask = st.active_mask & slot.supported_mask;
    // Keep raw frames separate from the filtered output. Reusing the
    // composite for temporal input would feed trails back into the next frame.
    GlUint scene = gpu.scene_tex;
    const auto target = [&](FilterTarget& t, int tw, int th) {
        return ensure_gl_rgba_texture(gl, t.texture, t.width, t.height, tw, th);
    };
    const auto filter = [&](const ScreenFilter& f, GlUint image, GlUint aux, const float* params,
                            FilterTarget& dest, int tw, int th) {
        if (!f.program || f.pos < 0 || f.uv < 0 || !target(dest, tw, th)) return false;
        gl.BindFramebuffer(kGlFramebuffer, gpu.fbo);
        gl.FramebufferTexture2D(kGlFramebuffer, kGlColorAttachment0, kGlTexture2D, dest.texture, 0);
        if (gl.CheckFramebufferStatus(kGlFramebuffer) != kGlFramebufferComplete) return false;
        gl.Viewport(0, 0, tw, th);
        gl.UseProgram(f.program);
        bind_quad_attribs(f.pos, f.uv);
        gl.ActiveTexture(kGlTexture0);
        gl.BindTexture(kGlTexture2D, image);
        gl.Uniform1i(f.image, 0);
        gl.ActiveTexture(kGlTexture1);
        gl.BindTexture(kGlTexture2D, aux ? aux : image);
        gl.Uniform1i(f.aux, 1);
        gl.Uniform1i(f.has_aux, aux ? 1 : 0);
        const float viewport[4]{float(w), float(h), 1.0f / float(w), 1.0f / float(h)};
        gl.Uniform4fv(f.viewport, 1, viewport);
        gl.Uniform4fv(f.params, 1, params);
        gl.DrawArrays(kGlTriangleStrip, 0, 4);
        return true;
    };
    if ((eff_mask & ARK_POST_EFFECT_DEPTH_OF_FIELD) && gpu.depth.program) {
        const GlUint depth = copy_depth_attachment(gpu, prev_fbo, prev_vp);
        if (filter(gpu.depth, scene, depth, st.dof, gpu.filtered, w, h))
            scene = gpu.filtered.texture;
    }
    if ((eff_mask & ARK_POST_EFFECT_MOTION_BLUR) && gpu.flow.program && gpu.temporal.program) {
        const bool continuous = gpu.history_valid && gpu.previous.width == w && gpu.previous.height == h;
        if (continuous && filter(gpu.flow, gpu.scene_tex, gpu.previous.texture, st.motion_blur,
                                 gpu.velocity, (w + 3) / 4, (h + 3) / 4) &&
            filter(gpu.temporal, scene, gpu.velocity.texture, st.motion_blur, gpu.integrated, w, h)) {
            scene = gpu.integrated.texture;
        }
        std::swap(gpu.previous.texture, gpu.scene_tex);
        std::swap(gpu.previous.width, gpu.scene_w);
        std::swap(gpu.previous.height, gpu.scene_h);
        gpu.history_valid = true;
    } else {
        gpu.history_valid = false;
    }
    GlUint bloom_final_tex = scene;
    gpu.bloom_levels_last = 0;

    // 3. Optional 6-level Bloom FBO downsample + additive upsample pyramid
    if ((eff_mask & ARK_POST_EFFECT_BLOOM) != 0u) {
        const int32_t bw = std::max<int32_t>(2, w / 2);
        const int32_t bh = std::max<int32_t>(2, h / 2);
        const int32_t max_dim = std::max(bw, bh);
        const float diffusion = std::clamp(st.bloom_params[1], 1.0f, 10.0f);
        const float logs = std::log2(static_cast<float>(max_dim)) + diffusion - 10.0f;
        const float floor_logs = std::floor(logs);
        const uint32_t levels = static_cast<uint32_t>(
            std::clamp(floor_logs, 1.0f, static_cast<float>(kBloomLevels)));
        const float sample_scale = 0.5f + (logs - floor_logs);

        bool pyramid_ok = true;
        int32_t cur_w = bw;
        int32_t cur_h = bh;
        for (uint32_t i = 0; i < levels; ++i) {
            if (!ensure_gl_rgba_texture(gl, gpu.bloom_down[i], gpu.bloom_down_w[i], gpu.bloom_down_h[i], cur_w, cur_h) ||
                !ensure_gl_rgba_texture(gl, gpu.bloom_up[i], gpu.bloom_up_w[i], gpu.bloom_up_h[i], cur_w, cur_h)) {
                pyramid_ok = false;
                break;
            }
            cur_w = std::max<int32_t>(1, cur_w / 2);
            cur_h = std::max<int32_t>(1, cur_h / 2);
        }

        if (pyramid_ok) {
            gl.UseProgram(gpu.bloom_prog);
            bind_quad_attribs(gpu.a_bloom_pos, gpu.a_bloom_uv);
            gl.Uniform4fv(gpu.u_bloom_thresh, 1, st.bloom_threshold);
            const float exp_mult = (eff_mask & ARK_POST_EFFECT_AUTO_EXPOSURE) ? st.exposure[0] : 1.0f;
            const float bparams[4] = {
                st.bloom_params[0],
                (st.flags & ARK_POST_STATE_FLAG_BLOOM_FAST) ? 1.0f : 0.0f,
                sample_scale,
                exp_mult,
            };
            gl.Uniform4fv(gpu.u_bloom_params, 1, bparams);
            gl.Uniform1i(gpu.u_bloom_src_tex, 0);
            gl.Uniform1i(gpu.u_bloom_lrg_tex, 1);

            GlUint prev_tex = scene;
            int32_t prev_tw = w;
            int32_t prev_th = h;
            for (uint32_t i = 0; i < levels; ++i) {
                gl.BindFramebuffer(kGlFramebuffer, gpu.fbo);
                gl.FramebufferTexture2D(kGlFramebuffer, kGlColorAttachment0, kGlTexture2D, gpu.bloom_down[i], 0);
                if (gl.CheckFramebufferStatus(kGlFramebuffer) != kGlFramebufferComplete) {
                    pyramid_ok = false;
                    break;
                }
                gl.Viewport(0, 0, gpu.bloom_down_w[i], gpu.bloom_down_h[i]);
                gl.Uniform1i(gpu.u_bloom_mode, i == 0u ? 0 : 1);
                gl.Uniform2f(gpu.u_bloom_src_size, static_cast<float>(prev_tw), static_cast<float>(prev_th));
                gl.ActiveTexture(kGlTexture0);
                gl.BindTexture(kGlTexture2D, prev_tex);
                gl.DrawArrays(kGlTriangleStrip, 0, 4);
                prev_tex = gpu.bloom_down[i];
                prev_tw = gpu.bloom_down_w[i];
                prev_th = gpu.bloom_down_h[i];
            }

            if (pyramid_ok) {
                GlUint up_tex = gpu.bloom_down[levels - 1u];
                int32_t up_w = gpu.bloom_down_w[levels - 1u];
                int32_t up_h = gpu.bloom_down_h[levels - 1u];
                for (int32_t i = static_cast<int32_t>(levels) - 2; i >= 0; --i) {
                    const auto idx = static_cast<size_t>(i);
                    gl.BindFramebuffer(kGlFramebuffer, gpu.fbo);
                    gl.FramebufferTexture2D(kGlFramebuffer, kGlColorAttachment0, kGlTexture2D, gpu.bloom_up[idx], 0);
                    if (gl.CheckFramebufferStatus(kGlFramebuffer) != kGlFramebufferComplete) {
                        pyramid_ok = false;
                        break;
                    }
                    gl.Viewport(0, 0, gpu.bloom_up_w[idx], gpu.bloom_up_h[idx]);
                    gl.Uniform1i(gpu.u_bloom_mode, 2);
                    gl.Uniform2f(gpu.u_bloom_src_size, static_cast<float>(up_w), static_cast<float>(up_h));
                    gl.ActiveTexture(kGlTexture0);
                    gl.BindTexture(kGlTexture2D, up_tex);
                    gl.ActiveTexture(kGlTexture1);
                    gl.BindTexture(kGlTexture2D, gpu.bloom_down[idx]);
                    gl.DrawArrays(kGlTriangleStrip, 0, 4);
                    up_tex = gpu.bloom_up[idx];
                    up_w = gpu.bloom_up_w[idx];
                    up_h = gpu.bloom_up_h[idx];
                }
            }
        }
        if (!pyramid_ok) {
            // Never substitute scene color for a failed Bloom attachment.
            restore_gl_state();
            return false;
        }
        gpu.bloom_levels_last = levels;
        bloom_final_tex = (levels > 1u) ? gpu.bloom_up[0] : gpu.bloom_down[0];
    }

    // 4. Final composite pass back to the original scene framebuffer (before HUD visits!)
    gl.BindFramebuffer(kGlFramebuffer, static_cast<GlUint>(prev_fbo));
    gl.Viewport(prev_vp[0], prev_vp[1], w, h);
    gl.UseProgram(gpu.comp_prog);
    bind_quad_attribs(gpu.a_comp_pos, gpu.a_comp_uv);

    gl.Uniform1i(gpu.u_comp_effects, static_cast<GlInt>(eff_mask));
    gl.Uniform4fv(gpu.u_comp_lens, 2, st.lens);
    gl.Uniform4fv(gpu.u_comp_vignette, 3, st.vignette);
    gl.Uniform4fv(gpu.u_comp_chroma, 1, st.chroma);

    ++slot.grain_frame_counter;
    const float grain_u[4] = {
        static_cast<float>((slot.grain_frame_counter * 37u) & 255u),
        static_cast<float>((slot.grain_frame_counter * 91u) & 255u),
        st.grain[2],
        st.grain[1],
    };
    gl.Uniform4fv(gpu.u_comp_grain, 1, grain_u);
    gl.Uniform1f(gpu.u_comp_grain_int, st.grain[0]);
    gl.Uniform4fv(gpu.u_comp_bloom, 1, st.bloom_color);
    gl.Uniform4fv(gpu.u_comp_grade, 9, st.grade);

    const float vp_u[4] = {
        static_cast<float>(w),
        static_cast<float>(h),
        1.0f / static_cast<float>(w),
        1.0f / static_cast<float>(h),
    };
    gl.Uniform4fv(gpu.u_comp_viewport, 1, vp_u);
    gl.Uniform2f(gpu.u_comp_scene_size, static_cast<float>(w), static_cast<float>(h));
    gl.Uniform2f(gpu.u_comp_bloom_size,
                 static_cast<float>(gpu.bloom_down_w[0] > 0 ? gpu.bloom_down_w[0] : 1),
                 static_cast<float>(gpu.bloom_down_h[0] > 0 ? gpu.bloom_down_h[0] : 1));
    gl.Uniform1f(gpu.u_comp_exposure, (eff_mask & ARK_POST_EFFECT_AUTO_EXPOSURE) ? st.exposure[0] : 1.0f);

    gl.ActiveTexture(kGlTexture0);
    gl.BindTexture(kGlTexture2D, scene);
    gl.Uniform1i(gpu.u_comp_scene_tex, 0);

    gl.ActiveTexture(kGlTexture1);
    gl.BindTexture(kGlTexture2D, bloom_final_tex);
    gl.Uniform1i(gpu.u_comp_bloom_tex, 1);

    gl.DrawArrays(kGlTriangleStrip, 0, 4);

    // 5. 100% restore saved GLES 2.0 state so HUD and pause menu render completely clean!
    restore_gl_state();
    return true;
}

ArkGraphicsPostStatus GraphicsPostService::post_attach(const ArkModContext* ctx,
                                                       uint64_t scene_h,
                                                       int32_t z_order,
                                                       uint32_t requested_mask,
                                                       uint32_t* out_supported_mask,
                                                       uint64_t* out_pass_id,
                                                       const char* depth_fragment,
                                                       const char* flow_fragment,
                                                       const char* temporal_fragment) {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "post_attach", &mod_id); st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (!out_supported_mask || !out_pass_id || scene_h == kInvalidNodeHandle || requested_mask == 0u) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    *out_supported_mask = 0u;
    *out_pass_id = 0u;
    if (!ui_ || !ui_->is_valid(scene_h)) return ARK_GRAPHICS_POST_NOT_FOUND;
    if (!track_owner(mod_id)) return ARK_GRAPHICS_POST_UNAVAILABLE;

    // Clients opt into depth and temporal stages by supplying their own
    // filters. Old clients retain the original set of built-in effects.
    const auto supplied = [](const char* s) { return s && *s && std::strlen(s) <= 32768u; };
    uint32_t supported_mask = requested_mask & ARK_POST_EFFECT_CORE_7;
    if ((requested_mask & ARK_POST_EFFECT_DEPTH_OF_FIELD) && supplied(depth_fragment))
        supported_mask |= ARK_POST_EFFECT_DEPTH_OF_FIELD;
    if ((requested_mask & ARK_POST_EFFECT_MOTION_BLUR) && supplied(flow_fragment) && supplied(temporal_fragment))
        supported_mask |= ARK_POST_EFFECT_MOTION_BLUR;
    if (supported_mask == 0u) {
        return ARK_GRAPHICS_POST_UNSUPPORTED;
    }

    int32_t effective_z = z_order;
    if (z_order == ARK_POST_Z_BEFORE_HUD) {
        int32_t hud_z = 100;
        if (gameplay_ && gameplay_->is_active()) {
            const ArkNodeHandle hud_h = gameplay_->ui_layer_handle();
            if (hud_h != kInvalidNodeHandle) {
                if (auto hz = ui_->get_local_z_order(hud_h)) hud_z = *hz;
            }
        }
        effective_z = (hud_z > std::numeric_limits<int32_t>::min()) ? (hud_z - 1) : hud_z;
    }

    ArkNodeHandle marker_h = kInvalidNodeHandle;
    void* marker_raw = nullptr;
    void** orig_vt = nullptr;
    std::vector<void*> shadow_vt;

    if (ui_->has_native_cocos_nodes()) {
        if (!node_create_addr_ || !renderer_render_addr_ || !gl_proc_loader_) {
            log(ARK_LOG_WARN, "post_attach unavailable: missing native Node::create, Renderer::render, or GL loader");
            return ARK_GRAPHICS_POST_UNAVAILABLE;
        }
        void* raw_scene = ui_->raw_node_of(scene_h);
        void* owner_scene = ui_->owner_scene_of(scene_h);
        if (!raw_scene) return ARK_GRAPHICS_POST_NO_ACTIVE_SCENE;
        void* raw_node = reinterpret_cast<NodeCreateFn>(node_create_addr_)();
        if (!raw_node) return ARK_GRAPHICS_POST_UNAVAILABLE;
        marker_h = ui_->wrap_mod_node(mod_id, raw_node, owner_scene ? owner_scene : raw_scene, scene_h);
        if (marker_h == kInvalidNodeHandle) return ARK_GRAPHICS_POST_UNAVAILABLE;
        const auto& b = bindings_.get();
        bindings::CocosNodeView(raw_scene, b).add_child(raw_node, effective_z);
        marker_raw = raw_node;
        const size_t slot_count = std::max<size_t>(b.cocos_node.expected_slot_count, 161u);
        const size_t draw_slot = b.cocos_node.draw_slot;
        orig_vt = *reinterpret_cast<void***>(raw_node);
        if (orig_vt && draw_slot > 0u && draw_slot < slot_count && orig_vt[draw_slot] &&
            bindings::CocosNodeView(raw_node, b).get_parent() == raw_scene) {
            // Preserve the 2 Itanium ABI metadata words (offset-to-top, RTTI) at [-2], [-1].
            shadow_vt.resize(slot_count + 2u, nullptr);
            std::memcpy(shadow_vt.data(), orig_vt - 2, (slot_count + 2u) * sizeof(void*));
            shadow_vt[2u + draw_slot] = reinterpret_cast<void*>(&post_marker_draw_trampoline);
        } else {
            (void)ui_->remove_node(marker_h);
            return ARK_GRAPHICS_POST_UNAVAILABLE;
        }
    } else {
        marker_h = ui_->create_draw_node(mod_id, scene_h, effective_z);
        if (marker_h == kInvalidNodeHandle) {
            marker_h = ui_->create_sprite(mod_id, scene_h, "img/white.png", effective_z);
        }
        if (marker_h == kInvalidNodeHandle) return ARK_GRAPHICS_POST_UNAVAILABLE;
        marker_raw = ui_->raw_node_of(marker_h);
    }

    uint64_t new_id = 0u;
    {
        std::lock_guard lock(mutex_);
        size_t free_idx = kMaxPostPasses;
        for (size_t i = 0; i < kMaxPostPasses; ++i) {
            if (!post_passes_[i] || !post_passes_[i]->active) {
                free_idx = i;
                break;
            }
        }
        if (free_idx == kMaxPostPasses) {
            if (ui_ && marker_h != kInvalidNodeHandle) (void)ui_->remove_node(marker_h);
            return ARK_GRAPHICS_POST_LIMIT_EXCEEDED;
        }
        if (!post_passes_[free_idx]) {
            post_passes_[free_idx] = std::make_unique<PostPassSlot>();
        }
        auto& slot = *post_passes_[free_idx];
        slot.active = true;
        slot.pass_id = next_post_pass_id_++;
        slot.owner_mod_id = std::string(mod_id);
        slot.scene_handle = scene_h;
        slot.marker_handle = marker_h;
        slot.marker_raw_node = marker_raw;
        slot.marker_orig_vtable = orig_vt;
        slot.shadow_vtable_storage = std::move(shadow_vt);
        slot.z_order = effective_z;
        slot.requested_mask = requested_mask;
        slot.supported_mask = supported_mask;
        slot.gpu = {};
        slot.gpu.depth.source = (supported_mask & ARK_POST_EFFECT_DEPTH_OF_FIELD) ? depth_fragment : "";
        slot.gpu.flow.source = (supported_mask & ARK_POST_EFFECT_MOTION_BLUR) ? flow_fragment : "";
        slot.gpu.temporal.source = (supported_mask & ARK_POST_EFFECT_MOTION_BLUR) ? temporal_fragment : "";
        slot.state = {};
        slot.state.struct_size = static_cast<uint32_t>(sizeof(ArkPostProcessState));
        slot.grain_frame_counter = 0;
        slot.draw_count = 0;
        slot.bypass_count = 0;
        slot.flush_count = 0;
        slot.recreate_count = 0;
        if (slot.marker_raw_node && slot.shadow_vtable_storage.size() > 2u) {
            *reinterpret_cast<void***>(slot.marker_raw_node) = slot.shadow_vtable_storage.data() + 2;
        }
        new_id = slot.pass_id;
    }

    install_native_renderer_listener();
    *out_supported_mask = supported_mask;
    *out_pass_id = new_id;
    return ARK_GRAPHICS_POST_OK;
}

ArkGraphicsPostStatus GraphicsPostService::post_update(const ArkModContext* ctx,
                                                       uint64_t pass_id,
                                                       const ArkPostProcessState* state,
                                                       bool discontinuity) noexcept {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "post_update", &mod_id, /*hot_path=*/true);
        st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (pass_id == 0u || !state || state->struct_size != sizeof(ArkPostProcessState)) {
        return ARK_GRAPHICS_POST_INVALID_ARG;
    }
    std::lock_guard lock(mutex_);
    for (auto& slot_ptr : post_passes_) {
        if (!slot_ptr || !slot_ptr->active || slot_ptr->pass_id != pass_id) continue;
        if (slot_ptr->owner_mod_id != mod_id) return ARK_GRAPHICS_POST_INVALID_ARG;
        if (discontinuity || !(state->active_mask & ARK_POST_EFFECT_MOTION_BLUR))
            slot_ptr->gpu.history_valid = false;
        slot_ptr->state = *state;
        slot_ptr->state.active_mask = state->active_mask & slot_ptr->supported_mask;
        if (discontinuity || (state->flags & ARK_POST_STATE_FLAG_RESET_GRAIN_SEED) != 0u) {
            slot_ptr->grain_frame_counter = state->grain_frame_seed;
        }
        return ARK_GRAPHICS_POST_OK;
    }
    return ARK_GRAPHICS_POST_NOT_FOUND;
}

ArkGraphicsPostStatus GraphicsPostService::post_release(const ArkModContext* ctx, uint64_t pass_id) {
    std::string_view mod_id;
    if (const auto st = check_write_gate(ctx, "post_release", &mod_id); st != ARK_GRAPHICS_POST_OK) {
        return st;
    }
    if (pass_id == 0u) return ARK_GRAPHICS_POST_INVALID_ARG;
    std::vector<uint64_t> nodes_to_remove;
    bool found = false;
    {
        std::lock_guard lock(mutex_);
        for (auto& slot_ptr : post_passes_) {
            if (!slot_ptr || !slot_ptr->active || slot_ptr->pass_id != pass_id) continue;
            if (slot_ptr->owner_mod_id != mod_id) return ARK_GRAPHICS_POST_INVALID_ARG;
            destroy_post_pass_slot_locked(*slot_ptr, /*context_lost=*/false, nodes_to_remove);
            found = true;
            break;
        }
    }
    if (ui_) {
        for (uint64_t h : nodes_to_remove) (void)ui_->remove_node(h);
    }
    return found ? ARK_GRAPHICS_POST_OK : ARK_GRAPHICS_POST_NOT_FOUND;
}

bool GraphicsPostService::execute_post_pass(uint64_t pass_id, void* renderer) noexcept {
    if (pass_id == 0u) return false;
    std::lock_guard lock(mutex_);
    for (auto& slot_ptr : post_passes_) {
        if (!slot_ptr || !slot_ptr->active || slot_ptr->pass_id != pass_id) continue;
        auto& slot = *slot_ptr;
        // First-line zero-GPU-cost bypass when no effects are active!
        if ((slot.state.active_mask & slot.supported_mask) == 0u) {
            ++slot.bypass_count;
            return false;
        }
        // Flush all prior world/background/track commands before capturing framebuffer (HUD has not visited yet).
        void* effective_renderer = renderer;
        if (!effective_renderer && ui_ && ui_->has_native_cocos_nodes() && director_inst_addr_) {
            if (void* director = reinterpret_cast<DirectorInstFn>(director_inst_addr_)()) {
                effective_renderer = bindings::DirectorView(director, bindings_.get()).renderer();
            }
        }
        if (test_renderer_flush_hook_) {
            test_renderer_flush_hook_(effective_renderer);
            ++slot.flush_count;
        } else if (effective_renderer && renderer_render_addr_) {
            reinterpret_cast<RendererRenderFn>(renderer_render_addr_)(effective_renderer);
            ++slot.flush_count;
        }
        if (ui_ && ui_->has_native_cocos_nodes() &&
            (!effective_renderer || !renderer_render_addr_ || !gl_proc_loader_)) return false;
        if (gl_proc_loader_) {
            if (!run_post_gpu_pass(slot)) return false;
        } else {
            ++slot.grain_frame_counter;
        }
        ++slot.draw_count;
        return true;
    }
    return false;
}

void GraphicsPostService::on_post_marker_draw(void* raw_node, void* renderer) noexcept {
    if (!raw_node) return;
    uint64_t matched_pass_id = 0u;
    {
        std::lock_guard lock(mutex_);
        for (const auto& slot_ptr : post_passes_) {
            if (slot_ptr && slot_ptr->active && slot_ptr->marker_raw_node == raw_node) {
                matched_pass_id = slot_ptr->pass_id;
                break;
            }
        }
    }
    if (matched_pass_id != 0u) {
        (void)execute_post_pass(matched_pass_id, renderer);
    }
}

void GraphicsPostService::release_grab_gpu_locked(bool context_lost) noexcept {
    if (!context_lost && grab_tex_ != 0 && gl_proc_loader_) {
        using DeleteTexturesFn = void (*)(GlSizei, const GlUint*);
        if (auto del_tex = reinterpret_cast<DeleteTexturesFn>(gl_proc_loader_("glDeleteTextures"))) {
            del_tex(1, &grab_tex_);
        }
    }
    grab_tex_ = 0;
    grab_tex_w_ = 0;
    grab_tex_h_ = 0;
}

bool GraphicsPostService::ensure_managed_draw_hook_locked(uint64_t handle) {
    if (!ui_) return false;
    if (!ui_->has_native_cocos_nodes()) return true;
    if (managed_draw_hooks_.contains(handle)) return true;
    void* raw = ui_->raw_node_of(handle);
    if (!raw) return false;
    void** orig_vt = *reinterpret_cast<void***>(raw);
    // A Sprite has texture and blend methods beyond Node's last slot. Never
    // install a truncated table, nor copy an unknown third-party shadow.
    const auto it = draw_tables_.find(reinterpret_cast<uintptr_t>(orig_vt));
    if (it == draw_tables_.end()) return false;
    const auto [count, prefix] = it->second;
    const size_t slot = bindings_.get().cocos_node.draw_slot;
    if (prefix < 2 || slot == 0 || slot >= count || !orig_vt[slot]) return false;
    auto hk = std::make_unique<ManagedDrawHook>();
    hk->handle = handle;
    hk->raw_node = raw;
    hk->orig_vtable = orig_vt;
    hk->orig_draw = reinterpret_cast<ManagedDrawHook::DrawFn>(orig_vt[slot]);
    hk->shadow_vtable_storage.assign(orig_vt - prefix, orig_vt + count);
    auto** shadow = hk->shadow_vtable_storage.data() + prefix;
    shadow[slot] = reinterpret_cast<void*>(&managed_node_draw_trampoline);
    managed_draw_hooks_.emplace(handle, std::move(hk));
    *reinterpret_cast<void***>(raw) = shadow;
    return true;
}

void GraphicsPostService::remove_managed_draw_hook_locked(uint64_t handle) {
    auto it = managed_draw_hooks_.find(handle);
    if (it == managed_draw_hooks_.end()) return;
    if (it->second && it->second->raw_node && it->second->orig_vtable && ui_ &&
        ui_->raw_node_of(handle) == it->second->raw_node) {
        *reinterpret_cast<void***>(it->second->raw_node) = it->second->orig_vtable;
    }
    managed_draw_hooks_.erase(it);
}

bool GraphicsPostService::execute_managed_node_draw(uint64_t handle,
                                                    void* renderer,
                                                    const std::function<void()>& inner_draw) noexcept {
    if (handle == kInvalidNodeHandle) return false;
    bool grab_enabled = false;
    uint32_t blend_eq = ARK_BLEND_EQ_ADD;
    GlProcLoaderFn loader;
    std::function<void(void*)> flush_hook;
    {
        std::lock_guard lock(mutex_);
        if (!gl_caps_probed_.load(std::memory_order_acquire) && gl_proc_loader_) {
            probe_gl_capabilities_locked();
        }
        auto it = handles_.find(handle);
        if (it == handles_.end()) {
            if (inner_draw) inner_draw();
            return false;
        }
        grab_enabled = it->second.grab_pass_enabled;
        blend_eq = it->second.blend_equation;
        loader = gl_proc_loader_;
        flush_hook = test_renderer_flush_hook_;
    }

    Gles2Dispatch gl{};
    const bool has_gl = loader && gl.load(loader);
    if (grab_enabled) {
        void* eff_renderer = renderer;
        if (!eff_renderer && ui_ && ui_->has_native_cocos_nodes() && director_inst_addr_) {
            if (void* director = reinterpret_cast<DirectorInstFn>(director_inst_addr_)()) {
                eff_renderer = bindings::DirectorView(director, bindings_.get()).renderer();
            }
        }
        if (flush_hook) {
            flush_hook(eff_renderer);
        } else if (eff_renderer && renderer_render_addr_) {
            reinterpret_cast<RendererRenderFn>(renderer_render_addr_)(eff_renderer);
        }
    }

    GlInt prev_active_tex = static_cast<GlInt>(kGlTexture0);
    GlInt prev_tex1 = 0;
    GlInt prev_vp[4]{0, 0, 0, 0};
    bool captured_grab = false;
    if (grab_enabled && has_gl) {
        gl.GetIntegerv(kGlViewport, prev_vp);
        gl.GetIntegerv(kGlActiveTexture, &prev_active_tex);
        gl.ActiveTexture(kGlTexture1);
        gl.GetIntegerv(kGlTextureBinding2D, &prev_tex1);
        const int32_t w = prev_vp[2];
        const int32_t h = prev_vp[3];
        std::lock_guard lock(mutex_);
        if (ensure_gl_rgba_texture(gl, grab_tex_, grab_tex_w_, grab_tex_h_, w, h)) {
            gl.BindTexture(kGlTexture2D, grab_tex_);
            gl.CopyTexSubImage2D(kGlTexture2D, 0, 0, 0, prev_vp[0], prev_vp[1], w, h);
            captured_grab = true;
            if (auto it = handles_.find(handle); it != handles_.end()) {
                ++it->second.grab_capture_count;
                it->second.uniform_ints["u_arkGrabTex"] = 1;
                it->second.uniform_vec4s["u_arkGrabViewport"] = {
                    static_cast<float>(prev_vp[0]), static_cast<float>(prev_vp[1]),
                    static_cast<float>(w), static_cast<float>(h)};
                if (ui_ && ui_->has_native_cocos_nodes() && node_shader_state_addr_) {
                    if (void* raw = ui_->raw_node_of(handle)) {
                        if (void* state = reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(raw)) {
                            if (shader_set_int_addr_) {
                                StackGameString u_tex("u_arkGrabTex");
                                reinterpret_cast<ShaderSetIntFn>(shader_set_int_addr_)(state, u_tex.ptr(), 1);
                            }
                            if (shader_set_vec4_addr_) {
                                StackGameString u_vp("u_arkGrabViewport");
                                const float vp4[4]{
                                    static_cast<float>(prev_vp[0]), static_cast<float>(prev_vp[1]),
                                    static_cast<float>(w), static_cast<float>(h)};
                                reinterpret_cast<ShaderSetVec4Fn>(shader_set_vec4_addr_)(state, u_vp.ptr(), vp4);
                            }
                        }
                    }
                }
            }
        }
        gl.ActiveTexture(static_cast<GlEnum>(prev_active_tex));
    }

    GlInt prev_eq = static_cast<GlInt>(kGlFuncAdd);
    bool applied_eq = false;
    if (blend_eq != ARK_BLEND_EQ_ADD && has_gl && gl.BlendEquation) {
        gl.GetIntegerv(kGlBlendEquationRgb, &prev_eq);
        if (prev_eq == 0) prev_eq = static_cast<GlInt>(kGlFuncAdd);
        gl.BlendEquation(blend_eq);
        applied_eq = true;
        std::lock_guard lock(mutex_);
        if (auto it = handles_.find(handle); it != handles_.end()) {
            ++it->second.blend_eq_apply_count;
        }
    }

    if (inner_draw) {
        inner_draw();
    }

    if (applied_eq && has_gl && gl.BlendEquation) {
        gl.BlendEquation(static_cast<GlEnum>(prev_eq));
    }
    if (captured_grab && has_gl) {
        gl.ActiveTexture(kGlTexture1);
        gl.BindTexture(kGlTexture2D, static_cast<GlUint>(prev_tex1));
        gl.ActiveTexture(static_cast<GlEnum>(prev_active_tex));
    }
    return captured_grab || applied_eq;
}

void GraphicsPostService::on_managed_node_draw(void* raw_node,
                                               void* renderer,
                                               const float* transform,
                                               uint32_t flags, uint16_t camera_mask) noexcept {
    if (!raw_node) return;
    uint64_t matched_handle = kInvalidNodeHandle;
    ManagedDrawHook::DrawFn orig_draw = nullptr;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [h, hk] : managed_draw_hooks_) {
            if (hk && hk->raw_node == raw_node) {
                matched_handle = h;
                orig_draw = hk->orig_draw;
                break;
            }
        }
    }
    if (matched_handle != kInvalidNodeHandle) {
        (void)execute_managed_node_draw(matched_handle, renderer, [&]() {
            if (orig_draw) orig_draw(raw_node, renderer, transform, flags, camera_mask);
        });
    } else if (orig_draw) {
        orig_draw(raw_node, renderer, transform, flags, camera_mask);
    }
}

void* GraphicsPostService::acquire_note_depth_clip_program_state(uint32_t clip_mask,
                                                                 const float entrance_plane[4]) {
    if (depth_clip_compile_fail_for_test_.load(std::memory_order_acquire)) {
        return nullptr;
    }
    const uint64_t cur_gen = renderer_generation_.load(std::memory_order_acquire);
    std::lock_guard lock(mutex_);
    if (ui_ && ui_->has_native_cocos_nodes()) {
        if (!shader_create_addr_ || !node_create_addr_ || !node_shader_state_addr_) return nullptr;
        if (!depth_clip_native_program_ || !depth_clip_native_state_ || depth_clip_compiled_gen_ != cur_gen) {
            void* prog = compile_native_program(kNoteDepthClipVertSrc, kNoteDepthClipFragSrc);
            if (!prog) return nullptr;
            void* state = nullptr;
            if (void* tmp_node = reinterpret_cast<NodeCreateFn>(node_create_addr_)()) {
                if (bindings::CocosNodeView(tmp_node, bindings_.get()).try_set_gl_program(prog)) {
                    if (shader_refresh_addr_) {
                        reinterpret_cast<ShaderRefreshFn>(shader_refresh_addr_)(prog);
                    }
                    state = reinterpret_cast<NodeShaderStateFn>(node_shader_state_addr_)(tmp_node);
                    if (state && ref_retain_addr_) {
                        reinterpret_cast<RefRetainFn>(ref_retain_addr_)(state);
                    }
                }
            }
            if (!state) {
                release_native_ref(prog);
                return nullptr;
            }
            if (depth_clip_native_state_) {
                release_native_ref(depth_clip_native_state_);
            }
            if (depth_clip_native_program_) {
                release_native_ref(depth_clip_native_program_);
            }
            depth_clip_native_program_ = prog;
            depth_clip_native_state_ = state;
            depth_clip_compiled_gen_ = cur_gen;
            ++depth_clip_compile_count_;
        }
        depth_clip_last_mask_ = clip_mask;
        if (entrance_plane) {
            std::memcpy(depth_clip_last_plane_.data(), entrance_plane, 4 * sizeof(float));
        } else {
            depth_clip_last_plane_ = {0.0f, 0.0f, 0.0f, 0.0f};
        }
        if (depth_clip_native_state_ && shader_set_vec4_addr_ && shader_set_float_addr_) {
            StackGameString u_plane("u_arkClipPlane");
            StackGameString u_en("u_arkClipEnabled");
            const float en_val = ((clip_mask & ARK_NOTE_DEPTH_CLIP_ENTRANCE_PLANE) != 0u) ? 1.0f : 0.0f;
            reinterpret_cast<ShaderSetVec4Fn>(shader_set_vec4_addr_)(
                depth_clip_native_state_, u_plane.ptr(), depth_clip_last_plane_.data());
            reinterpret_cast<ShaderSetFloatFn>(shader_set_float_addr_)(
                depth_clip_native_state_, u_en.ptr(), en_val);
        }
        ++depth_clip_uniform_updates_;
        return depth_clip_native_state_;
    }

    if (depth_clip_compiled_gen_ != cur_gen) {
        depth_clip_compiled_gen_ = cur_gen;
        ++depth_clip_compile_count_;
    }
    depth_clip_last_mask_ = clip_mask;
    if (entrance_plane) {
        std::memcpy(depth_clip_last_plane_.data(), entrance_plane, 4 * sizeof(float));
    } else {
        depth_clip_last_plane_ = {0.0f, 0.0f, 0.0f, 0.0f};
    }
    ++depth_clip_uniform_updates_;
    return &depth_clip_host_token_;
}

bool GraphicsPostService::is_note_depth_clip_ready() const noexcept {
    if (depth_clip_compile_fail_for_test_.load(std::memory_order_acquire)) return false;
    if (ui_ && ui_->has_native_cocos_nodes()) {
        return shader_create_addr_ != 0 && node_create_addr_ != 0 && node_shader_state_addr_ != 0;
    }
    return true;
}

std::string_view GraphicsPostService::note_depth_clip_vertex_source() noexcept {
    return kNoteDepthClipVertSrc;
}

DepthClipInspection GraphicsPostService::inspect_depth_clip_state() const {
    std::lock_guard lock(mutex_);
    DepthClipInspection out{};
    out.compiled_generation = depth_clip_compiled_gen_;
    out.compile_count = depth_clip_compile_count_;
    out.uniform_update_count = depth_clip_uniform_updates_;
    out.last_clip_mask = depth_clip_last_mask_;
    out.last_plane = depth_clip_last_plane_;
    out.ready = is_note_depth_clip_ready();
    return out;
}

void GraphicsPostService::unregister_mod(std::string_view mod_id) {
    if (mod_id.empty()) return;
    std::vector<uint64_t> nodes_to_remove;
    std::vector<void*> refs_to_release;
    {
        std::lock_guard lock(mutex_);
        for (auto& slot_ptr : post_passes_) {
            if (slot_ptr && slot_ptr->active && slot_ptr->owner_mod_id == mod_id) {
                destroy_post_pass_slot_locked(*slot_ptr, /*context_lost=*/false, nodes_to_remove);
            }
        }
        for (auto it = handles_.begin(); it != handles_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                remove_managed_draw_hook_locked(it->first);
                nodes_to_remove.push_back(it->first);
                if (it->second.owned_texture) refs_to_release.push_back(it->second.owned_texture);
                last_bitmaps_.erase(it->first);
                it = handles_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = programs_.begin(); it != programs_.end();) {
            if (it->second.owner_mod_id == mod_id) {
                if (it->second.native_program) refs_to_release.push_back(it->second.native_program);
                it = programs_.erase(it);
            } else {
                ++it;
            }
        }
        std::erase_if(renderer_callbacks_, [&](const RendererCallbackRecord& r) {
            return r.owner_mod_id == mod_id;
        });
    }
    // Reverse order removal preserves child-before-parent teardown invariants.
    std::sort(nodes_to_remove.begin(), nodes_to_remove.end(), std::greater<uint64_t>());
    if (ui_) {
        for (uint64_t h : nodes_to_remove) (void)ui_->remove_node(h);
    }
    for (void* r : refs_to_release) release_native_ref(r);
}

void GraphicsPostService::notify_renderer_recreated() {
    const uint64_t gen = renderer_generation_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    std::vector<RendererCallbackRecord> cbs;
    std::vector<void*> old_refs;
    std::function<void()> depth_clip_cb;
    {
        std::lock_guard lock(mutex_);
        // 1. Mark all post-process passes & GrabPass texture as context-lost.
        for (auto& slot_ptr : post_passes_) {
            if (slot_ptr && slot_ptr->active) {
                release_gpu_resources_for_slot(slot_ptr->gpu, /*context_lost=*/true);
                ++slot_ptr->recreate_count;
            }
        }
        release_grab_gpu_locked(/*context_lost=*/true);
        if (depth_clip_native_state_) {
            old_refs.push_back(depth_clip_native_state_);
            depth_clip_native_state_ = nullptr;
        }
        if (depth_clip_native_program_) {
            old_refs.push_back(depth_clip_native_program_);
            depth_clip_native_program_ = nullptr;
        }
        depth_clip_compiled_gen_ = 0;
        depth_clip_cb = depth_clip_recreated_cb_;

        // 2. Rebuild custom shader programs first (strict dependency order: program -> texture -> bind -> uniforms).
        if (ui_ && ui_->has_native_cocos_nodes() && shader_create_addr_) {
            for (auto& [_, prog] : programs_) {
                void* rebuilt = compile_native_program(prog.vert_src, prog.frag_src);
                if (rebuilt) {
                    if (prog.native_program) old_refs.push_back(prog.native_program);
                    prog.native_program = rebuilt;
                }
            }
        }

        // 3. Re-upload cached rich-text bitmaps WITHOUT re-rasterization (fail-closed if upload fails).
        for (auto& [h, rec] : handles_) {
            auto bit = last_bitmaps_.find(h);
            if (bit != last_bitmaps_.end() && bit->second.width > 0 && bit->second.height > 0 &&
                !bit->second.rgba.empty()) {
                bool upload_ok = true;
                void* new_tex = nullptr;
                if (test_text_upload_hook_ && !test_text_upload_hook_(h, bit->second)) {
                    upload_ok = false;
                } else if (ui_ && ui_->has_native_cocos_nodes()) {
                    void* raw = ui_->raw_node_of(h);
                    const auto vt = raw ? reinterpret_cast<uintptr_t>(core::ShadowVTableManager::canonical_vtable(raw)) : 0;
                    if (vt && (vt == sprite_vt_ || vt == deformable_sprite_vt_) && ref_release_addr_) {
                        new_tex = upload_rgba_texture(bit->second, rec.wrap_mode);
                    }
                    upload_ok = new_tex != nullptr;
                    if (upload_ok) {
                        const bindings::CocosSpriteView sv(raw, bindings_.get());
                        sv.set_texture_vcall(new_tex);
                        upload_ok = sv.get_texture_vcall() == new_tex;
                        if (upload_ok) {
                            sv.set_texture_rect_vcall({0.0f, 0.0f, static_cast<float>(bit->second.width),
                                                       static_cast<float>(bit->second.height)});
                        } else {
                            old_refs.push_back(new_tex);
                        }
                    }
                }
                if (upload_ok) {
                    if (rec.owned_texture) old_refs.push_back(rec.owned_texture);
                    rec.owned_texture = new_tex;
                    rec.text_upload_generation = gen;
                    ++rec.text_upload_count;
                }
            }

            // 4. Re-bind custom programs & replay UV transform + stored uniforms.
            if (!rec.program_key.empty()) {
                bool bound = true;
                if (ui_ && ui_->has_native_cocos_nodes()) {
                    bound = false;
                    if (auto pit = programs_.find(rec.program_key);
                        pit != programs_.end() && pit->second.native_program) {
                        if (void* raw = ui_->raw_node_of(h)) {
                            bound = bind_native_program(raw, pit->second.native_program);
                        }
                    }
                }
                if (bound) {
                    rec.program_bind_generation = gen;
                    rec.uniform_vec4s["u_arkUvTransform"] = rec.uv_transform;
                    replay_handle_uniforms_native(h, rec);
                }
            }
        }
        cbs = renderer_callbacks_;
    }
    for (void* r : old_refs) release_native_ref(r);
    if (depth_clip_cb) depth_clip_cb();
    for (const auto& r : cbs) {
        if (r.activation && !r.activation->active()) continue;
        core::OwnerScope scope(r.activation);
        if (r.cb) r.cb(gen, r.user_data);
    }
}

void GraphicsPostService::on_gameplay_exit() {
    std::vector<uint64_t> nodes_to_remove;
    std::vector<void*> refs_to_release;
    {
        std::lock_guard lock(mutex_);
        write_latched_ = false;
        write_latched_run_id_ = 0;
        write_latched_owner_.reset();
        for (auto& slot_ptr : post_passes_) {
            if (slot_ptr && slot_ptr->active) {
                destroy_post_pass_slot_locked(*slot_ptr, /*context_lost=*/false, nodes_to_remove);
            }
        }
        release_grab_gpu_locked(/*context_lost=*/false);
        for (auto it = handles_.begin(); it != handles_.end();) {
            if (!ui_ || !ui_->is_valid(it->first)) {
                remove_managed_draw_hook_locked(it->first);
                if (it->second.owned_texture) refs_to_release.push_back(it->second.owned_texture);
                last_bitmaps_.erase(it->first);
                it = handles_.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (ui_) {
        for (uint64_t h : nodes_to_remove) (void)ui_->remove_node(h);
    }
    for (void* r : refs_to_release) release_native_ref(r);
}

std::optional<GraphicsPostHandleRecord> GraphicsPostService::inspect_handle(uint64_t handle) const {
    std::lock_guard lock(mutex_);
    if (auto it = handles_.find(handle); it != handles_.end()) {
        return it->second;
    }
    return std::nullopt;
}

std::optional<PostPassInspection> GraphicsPostService::inspect_post_pass(uint64_t pass_id) const {
    std::lock_guard lock(mutex_);
    for (const auto& slot_ptr : post_passes_) {
        if (slot_ptr && slot_ptr->active && slot_ptr->pass_id == pass_id) {
            PostPassInspection out{};
            out.pass_id = slot_ptr->pass_id;
            out.owner_mod_id = slot_ptr->owner_mod_id;
            out.scene_handle = slot_ptr->scene_handle;
            out.marker_handle = slot_ptr->marker_handle;
            out.z_order = slot_ptr->z_order;
            out.requested_mask = slot_ptr->requested_mask;
            out.supported_mask = slot_ptr->supported_mask;
            out.active_mask = slot_ptr->state.active_mask;
            out.draw_count = slot_ptr->draw_count;
            out.bypass_count = slot_ptr->bypass_count;
            out.flush_count = slot_ptr->flush_count;
            out.recreate_count = slot_ptr->recreate_count;
            out.bloom_levels_last = slot_ptr->gpu.bloom_levels_last;
            out.grain_frame_counter = slot_ptr->grain_frame_counter;
            out.gpu_initialized = slot_ptr->gpu.initialized;
            out.gpu_context_lost = slot_ptr->gpu.context_lost;
            out.state = slot_ptr->state;
            return out;
        }
    }
    return std::nullopt;
}

size_t GraphicsPostService::active_post_pass_count() const noexcept {
    std::lock_guard lock(mutex_);
    size_t count = 0;
    for (const auto& slot_ptr : post_passes_) {
        if (slot_ptr && slot_ptr->active) ++count;
    }
    return count;
}

bool GraphicsPostService::has_compiled_program(std::string_view key) const {
    std::lock_guard lock(mutex_);
    return programs_.contains(std::string(key));
}

std::optional<RichTextBitmap> GraphicsPostService::last_rasterized_bitmap(uint64_t handle) const {
    std::lock_guard lock(mutex_);
    if (auto it = last_bitmaps_.find(handle); it != last_bitmaps_.end()) {
        return it->second;
    }
    return std::nullopt;
}

} // namespace ark::runtime
