#include "sc_post_adapter.hpp"
#include "sc_lens_filters.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ark_scenecontrol_ext {

namespace {

using ark_scenecontrol::ScNodeOp;
using ark_scenecontrol::ScPostEffectKind;
using ark_scenecontrol::kInvalidNode;

struct PostEffectMeta {
    ScPostEffectKind kind;
    uint32_t bit;
    const char* name;
    uint8_t override_count;
    uint8_t value_count;
    uint8_t tail_kind; // 0=none, 1=bool, 2=int(0..1)
};

constexpr std::array<PostEffectMeta, ScPostProcessAdapter::kEffectCount> kPostMeta = {{
    {ScPostEffectKind::AutoExposure,        ARK_POST_EFFECT_AUTO_EXPOSURE,        "autoExposure",         6,  7, 2},
    {ScPostEffectKind::Bloom,               ARK_POST_EFFECT_BLOOM,                "bloom",                7, 13, 1},
    {ScPostEffectKind::ChromaticAberration, ARK_POST_EFFECT_CHROMATIC_ABERRATION, "chromaticAberration",  1,  1, 1},
    {ScPostEffectKind::ColorGrading,        ARK_POST_EFFECT_COLOR_GRADING,        "colorGrading",        19, 31, 0},
    {ScPostEffectKind::DepthOfField,        ARK_POST_EFFECT_DEPTH_OF_FIELD,       "depthOfField",         3,  3, 0},
    {ScPostEffectKind::Grain,               ARK_POST_EFFECT_GRAIN,                "grain",                3,  3, 0},
    {ScPostEffectKind::LensDistortion,      ARK_POST_EFFECT_LENS_DISTORTION,      "lensDistortion",       6,  6, 0},
    {ScPostEffectKind::MotionBlur,          ARK_POST_EFFECT_MOTION_BLUR,          "motionBlur",           2,  2, 0},
    {ScPostEffectKind::Vignette,            ARK_POST_EFFECT_VIGNETTE,             "vignette",             5, 12, 1},
}};

int effect_index_from_kind(ScPostEffectKind kind) noexcept {
    for (size_t i = 0; i < kPostMeta.size(); ++i) {
        if (kPostMeta[i].kind == kind) return static_cast<int>(i);
    }
    return -1;
}

float bounded(float n, float lo, float hi) noexcept {
    return std::fmin(std::fmax(n, lo), hi);
}

float gamma_to_linear(float n) noexcept {
    if (n <= 0.04045f) return n / 12.92f;
    if (n < 1.0f) return std::pow((n + 0.055f) / 1.055f, 2.4f);
    return std::pow(n, 2.2f);
}

float read_param(uint32_t overrides, const std::array<float, 31>& values,
                 uint32_t bit, uint32_t ch, float fallback) noexcept {
    if ((overrides & (1u << bit)) == 0u || ch >= values.size()) return fallback;
    const float v = values[ch];
    return std::isfinite(v) ? v : fallback;
}

void unpack_tint(uint32_t overrides, const std::array<float, 31>& values,
                 uint32_t bit, uint32_t first, float fallback, float out[4]) noexcept {
    for (uint32_t i = 0; i < 3u; ++i) {
        out[i] = read_param(overrides, values, bit, first + i, 255.0f * fallback) / 255.0f;
    }
    out[3] = 0.0f;
    const float lo = std::fmin(out[0], std::fmin(out[1], out[2]));
    const float val = std::fmax(out[0], std::fmax(out[1], out[2]));
    const float delta = val - lo;
    float sat = val > 0.0f ? (delta / val) : 0.0f;
    float hue = 0.0f;
    if (delta > 0.0f) {
        if (val == out[0]) hue = (out[1] - out[2]) / delta;
        else if (val == out[1]) hue = 2.0f + (out[2] - out[0]) / delta;
        else hue = 4.0f + (out[0] - out[1]) / delta;
        if (hue < 0.0f) hue += 6.0f;
    }
    hue = std::fmod(hue + read_param(overrides, values, bit, first + 4u, 0.0f) / 60.0f, 6.0f);
    sat = bounded(sat + read_param(overrides, values, bit, first + 5u, 0.0f), 0.0f, 1.0f);
    const float v = bounded(val + read_param(overrides, values, bit, first + 6u, 0.0f), 0.0f, 1.0f);
    if (sat == 0.0f) {
        out[0] = out[1] = out[2] = v;
        return;
    }
    if (hue < -1.0f) {
        out[0] = out[1] = out[2] = 0.0f;
        return;
    }
    static constexpr float kPhases[3] = {0.0f, 4.0f, 2.0f};
    for (uint32_t i = 0; i < 3u; ++i) {
        const float t = std::fmod(hue + kPhases[i] + 6.0f, 6.0f);
        out[i] = v * (1.0f - sat + sat * bounded(std::fabs(t - 3.0f) - 1.0f, 0.0f, 1.0f));
    }
}

void prepare_color_grading(uint32_t overrides, const std::array<float, 31>& values, float out[36]) noexcept {
    std::memset(out, 0, sizeof(float) * 36u);
    auto row = [&](size_t r) -> float* { return out + r * 4u; };

    const float temp = bounded(read_param(overrides, values, 0, 0, 0.0f), -100.0f, 100.0f) / 60.0f;
    const float tint_off = bounded(read_param(overrides, values, 1, 1, 0.0f), -100.0f, 100.0f) / 1200.0f;
    const float x = 0.31271f - temp * (temp < 0.0f ? 0.1f : 0.05f);
    const float y = 2.87f * x - 3.0f * x * x - 0.27509507f + tint_off;
    const float X = x / y;
    const float Z = (1.0f - x - y) / y;
    row(0)[0] = 0.949237f / std::fmax(0.7328f * X + 0.4296f - 0.1624f * Z, 0.001f);
    row(0)[1] = 1.03542f / std::fmax(-0.7036f * X + 1.6975f + 0.0061f * Z, 0.001f);
    row(0)[2] = 1.08728f / std::fmax(0.0030f * X + 0.0136f + 0.9834f * Z, 0.001f);

    static constexpr uint32_t kMixerCol[3] = {0u, 2u, 1u};
    for (uint32_t i = 0; i < 3u; ++i) {
        row(1)[i] = read_param(overrides, values, 2, 2u + i, 255.0f) / 255.0f;
        for (uint32_t j = 0; j < 3u; ++j) {
            const uint32_t idx = 3u * i + kMixerCol[j];
            row(2u + i)[j] = read_param(overrides, values, 7u + idx, 10u + idx, i == j ? 100.0f : 0.0f) / 100.0f;
        }
    }

    for (uint32_t g = 0; g < 3u; ++g) {
        float rgb[3];
        for (uint32_t i = 0; i < 3u; ++i) {
            rgb[i] = read_param(overrides, values, 16u + g, 19u + 4u * g + i, 1.0f);
        }
        const float luma = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
        const float off = read_param(overrides, values, 16u + g, 22u + 4u * g, 0.0f) + (g ? 1.0f : 0.0f);
        for (uint32_t i = 0; i < 3u; ++i) {
            const float c = rgb[i] - luma + off;
            row(5u + g)[i] = (g == 1u) ? (1.0f / std::fmax(c, 0.001f)) : c;
        }
    }

    row(8)[0] = read_param(overrides, values, 3, 6, 180.0f) / 360.0f - 0.5f;
    row(8)[1] = 1.0f + read_param(overrides, values, 4, 7, 0.0f);
    // Contrast (bit 6, ch 9) and postExposure (bit 5, ch 8): neutral 1.0 when not overridden.
    row(8)[2] = 1.0f + bounded(read_param(overrides, values, 6, 9, 0.0f), -1.0f, 1.0f);
    row(8)[3] = std::exp2(bounded(read_param(overrides, values, 5, 8, 0.0f), -10.0f, 10.0f));
}

const char* unsupported_reason_for_bit(uint32_t bit) noexcept {
    if (bit == ARK_POST_EFFECT_DEPTH_OF_FIELD) {
        return "graphics backend does not accept a depth filter";
    }
    if (bit == ARK_POST_EFFECT_MOTION_BLUR) {
        return "graphics backend does not accept temporal filters";
    }
    return "post effect unsupported by active graphics backend";
}

} // namespace

ScPostProcessAdapter::~ScPostProcessAdapter() {
    teardown();
}

void ScPostProcessAdapter::bind_host_apis(const ArkModContext* ctx,
                                          const ArkGameplayVisualsAPI* visuals_api,
                                          const ArkGraphicsPostAPI* post_api) noexcept {
    ctx_ = ctx;
    visuals_api_ = visuals_api;
    post_api_ = post_api;
}

bool ScPostProcessAdapter::bind_graph(const ark_scenecontrol::ScGraph* graph) {
    reset_all();
    if (!graph) return false;

    for (uint32_t cid : graph->controller_nodes()) {
        if (graph->node_op(cid) != ScNodeOp::PostProcess) continue;
        const int idx = effect_index_from_kind(graph->node_post_effect(cid));
        if (idx < 0) continue;
        const auto& meta = kPostMeta[static_cast<size_t>(idx)];

        bool enabled = false;
        if (!graph->property_bool(cid, 0u, &enabled) || !enabled) continue;

        if (!graph->node_is_runnable(cid)) {
            diagnostics_.push_back({cid, meta.name, meta.bit, "controller degraded due to missing graph context"});
            continue;
        }
        if ((requested_mask_ & meta.bit) != 0u) {
            diagnostics_.push_back({cid, meta.name, meta.bit, "duplicate post-processing controller ignored"});
            continue;
        }

        auto& plan = effects_[static_cast<size_t>(idx)];
        plan = {};
        plan.graph_node_id = cid;
        plan.value_count = meta.value_count;

        const size_t first_ref = 1u + meta.override_count;
        for (uint32_t o = 0; o < meta.override_count; ++o) {
            bool ov = false;
            if (graph->property_bool(cid, 1u + o, &ov) && ov) {
                plan.overrides |= (1u << o);
            }
        }
        for (uint32_t v = 0; v < meta.value_count; ++v) {
            int32_t ref = -1;
            if (!graph->property_ref(cid, first_ref + v, &ref) || ref < 0) {
                plan = {};
                break;
            }
            const auto uref = static_cast<uint32_t>(ref);
            plan.channels[v].ref = uref;
            plan.channels[v].last_rev = 0u;
            if (graph->channel_varies(uref)) {
                plan.varying_mask |= (1u << v);
            }
        }
        if (plan.graph_node_id == kInvalidNode) continue;

        const size_t tail_idx = first_ref + meta.value_count;
        if (meta.tail_kind == 1u) {
            bool opt = false;
            if (graph->property_bool(cid, tail_idx, &opt) && opt) plan.option = 1u;
        } else if (meta.tail_kind == 2u) {
            double mode = 0.0;
            if (graph->property_number(cid, tail_idx, &mode)) {
                plan.option = static_cast<uint32_t>(mode != 0.0 ? 1u : 0u);
            }
        }
        requested_mask_ |= meta.bit;
    }

    cached_state_ = {};
    cached_state_.struct_size = static_cast<uint32_t>(sizeof(ArkPostProcessState));
    sampled_once_ = false;
    state_dirty_ = true;
    return requested_mask_ != 0u;
}

void ScPostProcessAdapter::record_unsupported_diagnostics() {
    const uint32_t missing = requested_mask_ & ~supported_mask_;
    for (size_t i = 0; i < kPostMeta.size(); ++i) {
        const auto& meta = kPostMeta[i];
        if ((missing & meta.bit) == 0u) continue;
        diagnostics_.push_back({
            effects_[i].graph_node_id,
            meta.name,
            meta.bit,
            unsupported_reason_for_bit(meta.bit),
        });
    }
}

bool ScPostProcessAdapter::attach_to_scene(uint64_t scene_handle, int32_t z_order) {
    if (requested_mask_ == 0u) return false;
    if (pass_id_ != 0u) return true;
    if (!ctx_ || !post_api_ || !ARK_API_HAS_FIELD(post_api_, ArkGraphicsPostAPI, post_attach) ||
        !post_api_->post_attach) {
        supported_mask_ = 0u;
        record_unsupported_diagnostics();
        return false;
    }

    uint64_t target_scene = scene_handle;
    if (target_scene == 0u && visuals_api_ && visuals_api_->resolve_native_visual_target) {
        ArkNativeVisualTargetHandle h{};
        h.struct_size = static_cast<uint32_t>(sizeof(h));
        if (visuals_api_->resolve_native_visual_target(ctx_, ARK_VISUAL_TARGET_SCENE, "scene", &h) ==
            ARK_GAMEPLAY_VISUALS_OK) {
            target_scene = h.node_handle;
        }
    }
    if (target_scene == 0u) return false;

    uint32_t sup = 0u;
    uint64_t pid = 0u;
    const bool wants_filters = (requested_mask_ & (ARK_POST_EFFECT_DEPTH_OF_FIELD | ARK_POST_EFFECT_MOTION_BLUR)) != 0;
    const bool filters = wants_filters && ARK_API_HAS_FIELD(post_api_, ArkGraphicsPostAPI, post_attach_with_filters)
                         && post_api_->post_attach_with_filters;
    const auto st = filters
        ? post_api_->post_attach_with_filters(ctx_, target_scene, z_order, requested_mask_,
                                               lens::depth, lens::flow, lens::temporal, &sup, &pid)
        : post_api_->post_attach(ctx_, target_scene, z_order, requested_mask_, &sup, &pid);
    supported_mask_ = sup & requested_mask_;
    record_unsupported_diagnostics();
    if (st != ARK_GRAPHICS_POST_OK || pid == 0u) {
        pass_id_ = 0u;
        return false;
    }
    pass_id_ = pid;
    state_dirty_ = true;
    sampled_once_ = false;
    return true;
}

bool ScPostProcessAdapter::sample_channels(const ark_scenecontrol::ScGraph& graph,
                                           uint32_t allowed_mask,
                                           bool discontinuity) noexcept {
    bool changed = !sampled_once_ || discontinuity || state_dirty_;
    const uint32_t active_candidates = requested_mask_ & allowed_mask;
    for (size_t i = 0; i < kPostMeta.size(); ++i) {
        if ((active_candidates & kPostMeta[i].bit) == 0u) continue;
        auto& plan = effects_[i];
        uint32_t field_mask = sampled_once_
                                  ? plan.varying_mask
                                  : ((plan.value_count >= 32u) ? 0xFFFFFFFFu : ((1u << plan.value_count) - 1u));
        for (uint32_t f = 0; field_mask != 0u && f < plan.value_count; ++f) {
            const uint32_t bit = 1u << f;
            if ((field_mask & bit) == 0u) continue;
            field_mask &= ~bit;
            auto& ch = plan.channels[f];
            if (ch.ref == kInvalidNode) continue;
            const uint64_t rev = graph.node_revision(ch.ref);
            if (sampled_once_ && rev == ch.last_rev) continue;
            ch.last_rev = rev;
            double v = 0.0;
            if (graph.number_value(ch.ref, &v) && std::isfinite(v)) {
                const float fv = static_cast<float>(v);
                if (plan.values[f] != fv || !sampled_once_) {
                    plan.values[f] = fv;
                    changed = true;
                }
            }
        }
    }
    sampled_once_ = true;
    return changed;
}

void ScPostProcessAdapter::rebuild_state_from_effects(uint32_t allowed_mask, bool discontinuity) noexcept {
    ArkPostProcessState next{};
    next.struct_size = static_cast<uint32_t>(sizeof(ArkPostProcessState));
    uint32_t mask = requested_mask_ & allowed_mask;
    uint32_t flags = 0u;
    next.exposure[0] = 1.0f;

    if (discontinuity) {
        grain_seed_counter_ = 0u;
        flags |= ARK_POST_STATE_FLAG_RESET_GRAIN_SEED;
    }

    // 1. LensDistortion
    if (mask & ARK_POST_EFFECT_LENS_DISTORTION) {
        const auto& e = effects_[6];
        const float n = read_param(e.overrides, e.values, 0, 0, 0.0f);
        const float sx = read_param(e.overrides, e.values, 1, 1, 1.0f);
        const float sy = read_param(e.overrides, e.values, 2, 2, 1.0f);
        if (n != 0.0f && (sx != 0.0f || sy != 0.0f)) {
            const float theta = std::fmin(160.0f, 1.6f * std::fmax(std::fabs(n), 1.0f)) * 0.017453292519943295f;
            next.lens[0] = read_param(e.overrides, e.values, 3, 3, 0.0f);
            next.lens[1] = read_param(e.overrides, e.values, 4, 4, 0.0f);
            next.lens[2] = std::fmax(sx, 0.0001f);
            next.lens[3] = std::fmax(sy, 0.0001f);
            next.lens[4] = n > 0.0f ? theta : (1.0f / theta);
            next.lens[5] = 2.0f * std::tan(theta * 0.5f);
            next.lens[6] = 1.0f / std::fmax(read_param(e.overrides, e.values, 5, 5, 1.0f), 0.0001f);
            next.lens[7] = n;
        } else {
            mask &= ~ARK_POST_EFFECT_LENS_DISTORTION;
        }
    }

    // 2. ChromaticAberration
    if (mask & ARK_POST_EFFECT_CHROMATIC_ABERRATION) {
        const auto& e = effects_[2];
        next.chroma[0] = 0.05f * read_param(e.overrides, e.values, 0, 0, 0.0f);
        next.chroma[1] = e.option ? 1.0f : 0.0f;
        if (e.option) flags |= ARK_POST_STATE_FLAG_CHROMA_FAST;
        if (next.chroma[0] <= 0.0f) {
            mask &= ~ARK_POST_EFFECT_CHROMATIC_ABERRATION;
        }
    }

    // 3. Vignette
    if (mask & ARK_POST_EFFECT_VIGNETTE) {
        const auto& e = effects_[8];
        unpack_tint(e.overrides, e.values, 0, 0, 0.0f, next.vignette);
        next.vignette[4] = read_param(e.overrides, e.values, 1, 7, 0.5f);
        next.vignette[5] = read_param(e.overrides, e.values, 1, 8, 0.5f);
        next.vignette[6] = 3.0f * read_param(e.overrides, e.values, 2, 9, 0.0f);
        next.vignette[7] = 5.0f * std::fmax(read_param(e.overrides, e.values, 3, 10, 0.2f), 0.0001f);
        next.vignette[8] = 6.0f - 5.0f * bounded(read_param(e.overrides, e.values, 4, 11, 1.0f), 0.0f, 1.0f);
        next.vignette[9] = e.option ? 1.0f : 0.0f;
        if (e.option) flags |= ARK_POST_STATE_FLAG_VIGNETTE_ROUNDED;
        if (next.vignette[6] <= 0.0f) {
            mask &= ~ARK_POST_EFFECT_VIGNETTE;
        }
    }

    // 4. Bloom (6-level pyramid parameters)
    if (mask & ARK_POST_EFFECT_BLOOM) {
        const auto& e = effects_[1];
        unpack_tint(e.overrides, e.values, 6, 6, 1.0f, next.bloom_color);
        for (int i = 0; i < 3; ++i) next.bloom_color[i] = gamma_to_linear(next.bloom_color[i]);
        next.bloom_color[3] = std::exp2(bounded(read_param(e.overrides, e.values, 0, 0, 0.0f) / 10.0f, 0.0f, 16.0f)) - 1.0f;
        const float th = gamma_to_linear(bounded(read_param(e.overrides, e.values, 1, 1, 1.0f), 0.0f, 65504.0f));
        const float knee = th * bounded(read_param(e.overrides, e.values, 2, 2, 0.5f), 0.0f, 1.0f) + 1e-5f;
        next.bloom_threshold[0] = th;
        next.bloom_threshold[1] = th - knee;
        next.bloom_threshold[2] = 2.0f * knee;
        next.bloom_threshold[3] = 0.25f / knee;
        next.bloom_params[0] = gamma_to_linear(bounded(read_param(e.overrides, e.values, 3, 3, 65472.0f), 0.0f, 65504.0f));
        next.bloom_params[1] = bounded(read_param(e.overrides, e.values, 4, 4, 7.0f), 1.0f, 10.0f);
        next.bloom_params[2] = bounded(read_param(e.overrides, e.values, 5, 5, 0.0f), -1.0f, 1.0f);
        next.bloom_params[3] = e.option ? 1.0f : 0.0f;
        if (e.option) flags |= ARK_POST_STATE_FLAG_BLOOM_FAST;
        if (next.bloom_color[3] <= 0.0f) {
            mask &= ~ARK_POST_EFFECT_BLOOM;
        }
    }

    // 5. Grain
    if (mask & ARK_POST_EFFECT_GRAIN) {
        const auto& e = effects_[5];
        next.grain[0] = 20.0f * read_param(e.overrides, e.values, 0, 0, 0.0f);
        next.grain[1] = 1.0f / std::fmax(read_param(e.overrides, e.values, 1, 1, 1.0f), 0.0001f);
        next.grain[2] = read_param(e.overrides, e.values, 2, 2, 0.8f);
        next.grain_frame_seed = grain_seed_counter_;
        if (next.grain[0] <= 0.0f) {
            mask &= ~ARK_POST_EFFECT_GRAIN;
        }
    }

    // 6. ColorGrading
    if (mask & ARK_POST_EFFECT_COLOR_GRADING) {
        const auto& e = effects_[3];
        prepare_color_grading(e.overrides, e.values, next.grade);
    }

    // 7. AutoExposure
    if (mask & ARK_POST_EFFECT_AUTO_EXPOSURE) {
        const auto& e = effects_[0];
        const float lo_ev = bounded(read_param(e.overrides, e.values, 1, 2, 0.0f), -32.0f, 32.0f);
        const float hi_ev = bounded(read_param(e.overrides, e.values, 2, 3, 0.0f), -32.0f, 32.0f);
        const float kv = std::fmax(read_param(e.overrides, e.values, 3, 4, 1.0f), 0.01f);
        const float lo_lin = std::exp2(std::fmin(lo_ev, hi_ev));
        const float hi_lin = std::exp2(std::fmax(lo_ev, hi_ev));
        next.exposure[0] = bounded(kv, lo_lin, hi_lin);
        next.exposure[1] = lo_lin;
        next.exposure[2] = hi_lin;
        next.exposure[3] = kv;
        if (e.option) flags |= ARK_POST_STATE_FLAG_EXPOSURE_FIXED;
    }

    // 8 & 9. Optional DepthOfField / MotionBlur (populated only when host explicitly supports them)
    if (mask & ARK_POST_EFFECT_DEPTH_OF_FIELD) {
        const auto& e = effects_[4];
        // Legacy DepthOfFieldController writes focusDistance.overrideState
        // twice and never overrides the stack aperture. The aperture channel
        // must still occupy its original serialized position.
        next.dof[0] = std::fmax(read_param(e.overrides, e.values, 1, 0, 10.0f), 0.1f);
        next.dof[1] = 5.6f;
        next.dof[2] = std::fmax(read_param(e.overrides, e.values, 2, 2, 50.0f), 0.0f);
        if (next.dof[2] <= 0.0f) mask &= ~ARK_POST_EFFECT_DEPTH_OF_FIELD;
    }
    if (mask & ARK_POST_EFFECT_MOTION_BLUR) {
        const auto& e = effects_[7];
        next.motion_blur[0] = bounded(read_param(e.overrides, e.values, 0, 0, 270.0f), 0.0f, 360.0f);
        next.motion_blur[1] = std::trunc(bounded(read_param(e.overrides, e.values, 1, 1, 10.0f), 4.0f, 32.0f));
        if (next.motion_blur[0] <= 0.0f) mask &= ~ARK_POST_EFFECT_MOTION_BLUR;
    }

    next.active_mask = mask;
    next.flags = flags;
    cached_state_ = next;
    state_dirty_ = false;
}

bool ScPostProcessAdapter::evaluate_only(const ark_scenecontrol::ScGraph* graph,
                                         bool discontinuity,
                                         uint32_t supported_mask_override) noexcept {
    if (!graph || requested_mask_ == 0u) return false;
    const uint32_t allowed = requested_mask_ & supported_mask_override;
    const bool changed = sample_channels(*graph, allowed, discontinuity);
    if (changed) {
        rebuild_state_from_effects(allowed, discontinuity);
    }
    return true;
}

bool ScPostProcessAdapter::update_frame(const ark_scenecontrol::ScGraph* graph,
                                        bool discontinuity) noexcept {
    if (!graph || requested_mask_ == 0u) return false;
    if (pass_id_ == 0u) {
        if (!attach_to_scene(0u, ARK_POST_Z_BEFORE_HUD)) return false;
    }
    const bool changed = sample_channels(*graph, supported_mask_, discontinuity);
    if (!changed) return true;
    rebuild_state_from_effects(supported_mask_, discontinuity);
    if (!ctx_ || !post_api_ || !ARK_API_HAS_FIELD(post_api_, ArkGraphicsPostAPI, post_update) ||
        !post_api_->post_update) {
        state_dirty_ = true;
        return false;
    }
    const auto st = post_api_->post_update(ctx_, pass_id_, &cached_state_, discontinuity);
    if (st == ARK_GRAPHICS_POST_OK) {
        ++push_count_;
        return true;
    }
    if (st == ARK_GRAPHICS_POST_NOT_FOUND || st == ARK_GRAPHICS_POST_NO_ACTIVE_SCENE) teardown();
    state_dirty_ = true;
    return false;
}

void ScPostProcessAdapter::teardown() noexcept {
    if (pass_id_ != 0u && ctx_ && post_api_ &&
        ARK_API_HAS_FIELD(post_api_, ArkGraphicsPostAPI, post_release) &&
        post_api_->post_release) {
        (void)post_api_->post_release(ctx_, pass_id_);
    }
    pass_id_ = 0u;
    supported_mask_ = 0u;
    sampled_once_ = false;
    state_dirty_ = true;
}

void ScPostProcessAdapter::reset_all() noexcept {
    teardown();
    requested_mask_ = 0u;
    push_count_ = 0u;
    grain_seed_counter_ = 0u;
    effects_ = {};
    cached_state_ = {};
    cached_state_.struct_size = static_cast<uint32_t>(sizeof(ArkPostProcessState));
    diagnostics_.clear();
}

} // namespace ark_scenecontrol_ext
