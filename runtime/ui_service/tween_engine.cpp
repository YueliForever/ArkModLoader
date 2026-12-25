#include "ui_service/tween_engine.hpp"

#include <algorithm>
#include <cmath>

namespace ark::runtime {

namespace {

constexpr float kPi = 3.14159265358979323846f;

float lerp(float a, float b, float t) noexcept {
    return a + (b - a) * t;
}

} // namespace

TweenEngine::TweenEngine(CocosBridge& bridge) : bridge_(bridge) {}

float TweenEngine::evaluate_ease(EaseType ease, float t) noexcept {
    t = std::clamp(t, 0.0f, 1.0f);
    switch (ease) {
        case EaseType::Linear:
            return t;
        case EaseType::InQuad:
            return t * t;
        case EaseType::OutQuad:
            return 1.0f - (1.0f - t) * (1.0f - t);
        case EaseType::InOutQuad:
            return t < 0.5f ? (2.0f * t * t) : (1.0f - std::pow(-2.0f * t + 2.0f, 2.0f) * 0.5f);
        case EaseType::InCubic:
            return t * t * t;
        case EaseType::OutCubic: {
            const float u = 1.0f - t;
            return 1.0f - u * u * u;
        }
        case EaseType::InOutCubic:
            return t < 0.5f ? (4.0f * t * t * t) : (1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) * 0.5f);
        case EaseType::OutExpo:
            return (t >= 1.0f) ? 1.0f : (1.0f - std::pow(2.0f, -10.0f * t));
        case EaseType::OutBack: {
            constexpr float c1 = 1.70158f;
            constexpr float c3 = c1 + 1.0f;
            const float u = t - 1.0f;
            return 1.0f + c3 * u * u * u + c1 * u * u;
        }
    }
    return t;
}

EaseType TweenEngine::parse_ease(std::string_view name) noexcept {
    if (name == "linear")       return EaseType::Linear;
    if (name == "in_quad")      return EaseType::InQuad;
    if (name == "out_quad")     return EaseType::OutQuad;
    if (name == "in_out_quad")  return EaseType::InOutQuad;
    if (name == "in_cubic")     return EaseType::InCubic;
    if (name == "out_cubic")    return EaseType::OutCubic;
    if (name == "in_out_cubic") return EaseType::InOutCubic;
    if (name == "out_expo")     return EaseType::OutExpo;
    if (name == "out_back")     return EaseType::OutBack;
    return EaseType::OutCubic;
}

float evaluate_tween_ease(EaseType ease, float t) noexcept {
    return TweenEngine::evaluate_ease(ease, t);
}

EaseType parse_tween_ease(std::string_view name) noexcept {
    return TweenEngine::parse_ease(name);
}

ArkTweenHandle TweenEngine::start(TweenSpec spec) {
    if (!bridge_.is_valid(spec.target)) return kInvalidTweenHandle;
    if (!std::isfinite(spec.from_a) || !std::isfinite(spec.from_b) ||
        !std::isfinite(spec.to_a) || !std::isfinite(spec.to_b) ||
        !std::isfinite(spec.duration_sec) || !std::isfinite(spec.delay_sec)) {
        return kInvalidTweenHandle;
    }
    if (spec.duration_sec <= 0.0f) spec.duration_sec = 0.0001f;
    if (spec.delay_sec < 0.0f) spec.delay_sec = 0.0f;

    if (spec.owner_mod_id.empty() && core::current_owner()) spec.owner_mod_id = core::current_owner()->mod_id;
    spec.on_complete = core::owned_callback(std::move(spec.on_complete));
    ActiveTween tw;
    tw.owner_scene = bridge_.owner_scene_of(spec.target);
    tw.spec = std::move(spec);

    std::lock_guard lock(mutex_);
    if (!ownership_.track(tw.spec.owner_mod_id, [this](std::string_view id) { unregister_mod(id); }, 510)) {
        return kInvalidTweenHandle;
    }
    tw.id = next_id_++;
    const ArkTweenHandle id = tw.id;
    tweens_.push_back(std::move(tw));
    return id;
}

void TweenEngine::tag_owner(ArkTweenHandle id, std::string_view owner_mod_id) {
    if (id == kInvalidTweenHandle || owner_mod_id.empty()) return;
    std::lock_guard lock(mutex_);
    for (auto& tw : tweens_) {
        if (tw.id == id && !tw.owner && !core::current_owner()) {
            tw.spec.owner_mod_id = std::string(owner_mod_id);
            return;
        }
    }
}

bool TweenEngine::cancel(ArkTweenHandle id) {
    std::lock_guard lock(mutex_);
    const size_t before = tweens_.size();
    tweens_.erase(
        std::remove_if(tweens_.begin(), tweens_.end(),
                       [&](const ActiveTween& t) { return t.id == id && core::same_owner(t.owner); }),
        tweens_.end());
    return tweens_.size() != before;
}

size_t TweenEngine::cancel_for_node(ArkNodeHandle target) {
    std::lock_guard lock(mutex_);
    const size_t before = tweens_.size();
    tweens_.erase(
        std::remove_if(tweens_.begin(), tweens_.end(),
                       [&](const ActiveTween& t) { return t.spec.target == target && core::same_owner(t.owner); }),
        tweens_.end());
    return before - tweens_.size();
}

size_t TweenEngine::cancel_for_scene(void* scene_ptr) {
    if (!scene_ptr) return 0;
    std::lock_guard lock(mutex_);
    const size_t before = tweens_.size();
    tweens_.erase(
        std::remove_if(tweens_.begin(), tweens_.end(),
                       [&](const ActiveTween& t) { return t.owner_scene == scene_ptr; }),
        tweens_.end());
    return before - tweens_.size();
}

size_t TweenEngine::unregister_mod(std::string_view owner_mod_id) {
    if (owner_mod_id.empty()) return 0;
    std::lock_guard lock(mutex_);
    const size_t before = tweens_.size();
    tweens_.erase(
        std::remove_if(tweens_.begin(), tweens_.end(),
                       [&](const ActiveTween& t) { return t.spec.owner_mod_id == owner_mod_id && t.owner == core::current_owner(); }),
        tweens_.end());
    return before - tweens_.size();
}

void TweenEngine::clear() {
    std::lock_guard lock(mutex_);
    tweens_.clear();
}

ArkTweenHandle TweenEngine::fx_fade(ArkNodeHandle target, uint8_t from_alpha, uint8_t to_alpha,
                                    float duration_sec, EaseType ease, float delay_sec) {
    TweenSpec s;
    s.target = target;
    s.property = TweenProperty::Opacity;
    s.ease = ease;
    s.from_a = static_cast<float>(from_alpha);
    s.to_a = static_cast<float>(to_alpha);
    s.duration_sec = duration_sec;
    s.delay_sec = delay_sec;
    return start(std::move(s));
}

ArkTweenHandle TweenEngine::fx_move(ArkNodeHandle target, float to_x, float to_y,
                                    float duration_sec, EaseType ease, float delay_sec) {
    auto cur = bridge_.get_position(target);
    if (!cur) return kInvalidTweenHandle;
    TweenSpec s;
    s.target = target;
    s.property = TweenProperty::Position;
    s.ease = ease;
    s.from_a = cur->x;
    s.from_b = cur->y;
    s.to_a = to_x;
    s.to_b = to_y;
    s.duration_sec = duration_sec;
    s.delay_sec = delay_sec;
    return start(std::move(s));
}

ArkTweenHandle TweenEngine::fx_scale(ArkNodeHandle target, float to_sx, float to_sy,
                                     float duration_sec, EaseType ease, float delay_sec) {
    auto cur = bridge_.get_scale(target);
    if (!cur) return kInvalidTweenHandle;
    TweenSpec s;
    s.target = target;
    s.property = TweenProperty::Scale;
    s.ease = ease;
    s.from_a = cur->x;
    s.from_b = cur->y;
    s.to_a = to_sx;
    s.to_b = to_sy;
    s.duration_sec = duration_sec;
    s.delay_sec = delay_sec;
    return start(std::move(s));
}

ArkTweenHandle TweenEngine::fx_rotate(ArkNodeHandle target, float from_deg, float to_deg,
                                      float duration_sec, EaseType ease, float delay_sec) {
    TweenSpec s;
    s.target = target;
    s.property = TweenProperty::Rotation;
    s.ease = ease;
    s.from_a = from_deg;
    s.to_a = to_deg;
    s.duration_sec = duration_sec;
    s.delay_sec = delay_sec;
    return start(std::move(s));
}

ArkTweenHandle TweenEngine::fx_shake(ArkNodeHandle target, float intensity_px, float duration_sec) {
    auto cur = bridge_.get_position(target);
    if (!cur) return kInvalidTweenHandle;
    TweenSpec s;
    s.target = target;
    s.property = TweenProperty::Shake;
    s.ease = EaseType::Linear;
    s.from_a = cur->x;
    s.from_b = cur->y;
    s.to_a = intensity_px;
    s.duration_sec = duration_sec;
    return start(std::move(s));
}

ArkTweenHandle TweenEngine::fx_flash(ArkNodeHandle target, uint8_t peak_opacity, float duration_sec) {
    TweenSpec s;
    s.target = target;
    s.property = TweenProperty::Opacity;
    s.ease = EaseType::OutQuad;
    s.from_a = 0.0f;
    s.to_a = static_cast<float>(peak_opacity);
    s.duration_sec = std::max(0.02f, duration_sec * 0.5f);
    s.ping_pong = true;
    s.repeat_count = 2; // Fade in then fade out
    return start(std::move(s));
}

ArkTweenHandle TweenEngine::fx_pulse(ArkNodeHandle target, float min_scale, float max_scale,
                                     float half_period_sec) {
    TweenSpec s;
    s.target = target;
    s.property = TweenProperty::Scale;
    s.ease = EaseType::InOutQuad;
    s.from_a = min_scale;
    s.from_b = min_scale;
    s.to_a = max_scale;
    s.to_b = max_scale;
    s.duration_sec = std::max(0.05f, half_period_sec);
    s.ping_pong = true;
    s.repeat_count = -1; // Infinite loop until cancelled or scene exit
    return start(std::move(s));
}

ArkTweenHandle TweenEngine::fx_bar_to(ArkNodeHandle bar_root, float to_progress,
                                      float duration_sec, EaseType ease) {
    auto cur = bridge_.get_bar_progress(bar_root);
    if (!cur) return kInvalidTweenHandle;
    TweenSpec s;
    s.target = bar_root;
    s.property = TweenProperty::BarProgress;
    s.ease = ease;
    s.from_a = *cur;
    s.to_a = std::clamp(to_progress, 0.0f, 1.0f);
    s.duration_sec = duration_sec;
    return start(std::move(s));
}

ArkTweenHandle TweenEngine::fx_shader_float(ArkNodeHandle target, std::string uniform_name,
                                            float from_val, float to_val,
                                            float duration_sec, EaseType ease) {
    TweenSpec s;
    s.target = target;
    s.property = TweenProperty::ShaderFloat;
    s.ease = ease;
    s.from_a = from_val;
    s.to_a = to_val;
    s.shader_uniform = std::move(uniform_name);
    s.duration_sec = duration_sec;
    return start(std::move(s));
}

void TweenEngine::apply_tween(const ActiveTween& tw, float eased_t) {
    const float u = tw.reversing ? (1.0f - eased_t) : eased_t;
    const auto& s = tw.spec;
    switch (s.property) {
        case TweenProperty::Position:
            bridge_.set_position(s.target, lerp(s.from_a, s.to_a, u), lerp(s.from_b, s.to_b, u));
            break;
        case TweenProperty::Scale:
            bridge_.set_scale(s.target, lerp(s.from_a, s.to_a, u), lerp(s.from_b, s.to_b, u));
            break;
        case TweenProperty::Opacity: {
            const float v = std::clamp(lerp(s.from_a, s.to_a, u), 0.0f, 255.0f);
            bridge_.set_opacity(s.target, static_cast<uint8_t>(std::lround(v)));
            break;
        }
        case TweenProperty::Rotation:
            bridge_.set_rotation(s.target, lerp(s.from_a, s.to_a, u));
            break;
        case TweenProperty::BarProgress:
            bridge_.set_bar_progress(s.target, lerp(s.from_a, s.to_a, u));
            break;
        case TweenProperty::ShaderFloat:
            bridge_.set_shader_float(s.target, s.shader_uniform, lerp(s.from_a, s.to_a, u));
            break;
        case TweenProperty::Shake: {
            const float damp = 1.0f - eased_t;
            const float phase = eased_t * kPi * 12.0f;
            const float ox = std::sin(phase) * s.to_a * damp;
            const float oy = std::cos(phase * 1.3f) * s.to_a * damp * 0.6f;
            bridge_.set_position(s.target, s.from_a + ox, s.from_b + oy);
            break;
        }
    }
}

size_t TweenEngine::tick(float dt) {
    if (!std::isfinite(dt) || dt <= 0.0f) return active_count();

    struct PendingStep {
        ActiveTween snapshot;
        float eased_t = 0.0f;
    };
    std::vector<PendingStep> steps;
    std::vector<std::function<void()>> completed_cbs;

    {
        std::lock_guard lock(mutex_);
        std::vector<ActiveTween> next_list;
        next_list.reserve(tweens_.size());

        for (auto& tw : tweens_) {
            if (!bridge_.is_valid(tw.spec.target)) {
                continue; // Drop tweens targeting destroyed/exited nodes automatically
            }

            tw.elapsed += dt;
            if (tw.elapsed < tw.spec.delay_sec) {
                next_list.push_back(std::move(tw));
                continue;
            }

            const float active_time = tw.elapsed - tw.spec.delay_sec;
            const float norm_t = std::clamp(active_time / tw.spec.duration_sec, 0.0f, 1.0f);
            const float eased = evaluate_ease(tw.spec.ease, norm_t);
            steps.push_back(PendingStep{tw, eased});

            if (active_time >= tw.spec.duration_sec) {
                const int completed_cycles =
                    (tw.spec.duration_sec > 0.0f)
                        ? std::max(1, static_cast<int>(std::floor(active_time / tw.spec.duration_sec)))
                        : 1;
                tw.cycles_done += completed_cycles;
                const bool done = (tw.spec.repeat_count >= 0 && tw.cycles_done >= tw.spec.repeat_count);
                if (done) {
                    if (tw.spec.on_complete) {
                        completed_cbs.push_back(std::move(tw.spec.on_complete));
                    }
                    continue;
                }
                const float rem = (tw.spec.duration_sec > 0.0f)
                                      ? std::fmod(active_time, tw.spec.duration_sec)
                                      : 0.0f;
                tw.elapsed = tw.spec.delay_sec + rem;
                if (tw.spec.ping_pong && (completed_cycles & 1) != 0) {
                    tw.reversing = !tw.reversing;
                }
            }
            next_list.push_back(std::move(tw));
        }
        tweens_ = std::move(next_list);
    }

    for (const auto& st : steps) {
        apply_tween(st.snapshot, st.eased_t);
    }
    for (const auto& cb : completed_cbs) {
        cb();
    }
    return active_count();
}

size_t TweenEngine::active_count() const {
    std::lock_guard lock(mutex_);
    return tweens_.size();
}

} // namespace ark::runtime
