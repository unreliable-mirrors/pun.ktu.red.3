#include <pun/engine/effect.hpp>

#include <cmath>

namespace pun::engine {

bool valid_effect_type(EffectType type) noexcept
{
    return type == EffectType::pass_through || type == EffectType::tremolo;
}

const char* effect_type_name(EffectType type) noexcept
{
    switch (type) {
    case EffectType::none: return "none";
    case EffectType::pass_through: return "TEST";
    case EffectType::tremolo: return "TREMOLO";
    }
    return "?";
}

EffectParams default_effect_params(EffectType type) noexcept
{
    EffectParams p;
    if (type == EffectType::pass_through) {
        p.values[PassThroughEffect::gain] = 1.0f;
    } else if (type == EffectType::tremolo) {
        p.values[TremoloEffect::rate_mode] = 0.0f;
        p.values[TremoloEffect::division] = 2.0f; // 1/8
        p.values[TremoloEffect::feel] = 0.0f;
        p.values[TremoloEffect::free_hz] = 4.0f;
        p.values[TremoloEffect::depth] = 0.5f;
        p.values[TremoloEffect::shape] = static_cast<float>(TremoloEffect::sine);
        p.values[TremoloEffect::stereo_phase] = 0.0f;
        p.values[TremoloEffect::on_scene_launch] = 1.0f;
    }
    return p;
}

std::unique_ptr<Effect> make_effect(EffectType type)
{
    switch (type) {
    case EffectType::pass_through: return std::make_unique<PassThroughEffect>();
    case EffectType::tremolo: return std::make_unique<TremoloEffect>();
    case EffectType::none: break;
    }
    return nullptr;
}

void PassThroughEffect::prepare(double sample_rate, std::uint32_t /*max_block*/)
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    frames_ = 0;
}

void PassThroughEffect::set_params(const EffectParams& params) noexcept
{
    const float g = params.values[gain];
    const float o = params.values[offset];
    const float t = params.values[tail_ms];
    gain_ = std::isfinite(g) ? g : 1.0f;
    offset_ = std::isfinite(o) ? o : 0.0f;
    tail_frames_ = std::isfinite(t) && t > 0.0f ? static_cast<std::uint32_t>(std::lround(t * rate_ / 1000.0)) : 0u;
}

void PassThroughEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    frames_ += frames;
    if (gain_ == 1.0f && offset_ == 0.0f) {
        return; // exactly as it is
    }
    for (std::uint32_t i = 0; i < frames; ++i) {
        left[i] = left[i] * gain_ + offset_;
        right[i] = right[i] * gain_ + offset_;
    }
}

void PassThroughEffect::copy_state_from(const Effect& other) noexcept
{
    frames_ = static_cast<const PassThroughEffect&>(other).frames_;
}

// ---- TREMOLO (issue #43) ----

namespace {

constexpr double two_pi = 6.283185307179586476925286766559;

double wrap(double phase) noexcept
{
    return phase - std::floor(phase);
}

// A parameter rounded to an index in [0, count), or `fallback` for NaN.
int index_param(float v, int count, int fallback) noexcept
{
    if (!std::isfinite(v)) {
        return fallback;
    }
    const long i = std::lround(v);
    return i < 0 ? 0 : i >= count ? count - 1 : static_cast<int>(i);
}

float clamp_param(float v, float lo, float hi, float fallback) noexcept
{
    if (std::isnan(v)) {
        return fallback;
    }
    return v < lo ? lo : v > hi ? hi : v;
}

// One frame of the slew limit: `g` moves toward `target` by at most `step`.
float slew(float g, float target, float step) noexcept
{
    const float d = target - g;
    return d > step ? g + step : d < -step ? g - step : target;
}

} // namespace

double TremoloEffect::cycle_beats(int division_index, int feel_index) noexcept
{
    // 1/2 = 2 beats, 1/4 = 1, 1/8 = 0.5, 1/16 = 0.25, 1/32 = 0.125.
    const int d = division_index < 0 ? 0 : division_index >= division_count ? division_count - 1 : division_index;
    const double straight = 2.0 / static_cast<double>(1 << d);
    switch (feel_index) {
    case 1: return straight * 2.0 / 3.0; // triplet
    case 2: return straight * 1.5;       // dotted
    default: return straight;
    }
}

float TremoloEffect::level(int shape_index, double phase) noexcept
{
    const double p = wrap(phase);
    switch (shape_index) {
    case triangle: return static_cast<float>(std::fabs(1.0 - 2.0 * p));
    case square: return p < 0.5 ? 1.0f : 0.0f;
    case saw_up: return static_cast<float>(p);
    case saw_down: return static_cast<float>(1.0 - p);
    default: return static_cast<float>(0.5 + 0.5 * std::cos(two_pi * p)); // sine
    }
}

const char* TremoloEffect::division_name(int division_index, int feel_index) noexcept
{
    static constexpr const char* names[division_count][feel_count] = {
        {"1/2", "1/2T", "1/2D"},     {"1/4", "1/4T", "1/4D"},     {"1/8", "1/8T", "1/8D"},
        {"1/16", "1/16T", "1/16D"}, {"1/32", "1/32T", "1/32D"},
    };
    if (division_index < 0 || division_index >= division_count || feel_index < 0 || feel_index >= feel_count) {
        return "?";
    }
    return names[division_index][feel_index];
}

void TremoloEffect::prepare(double sample_rate, std::uint32_t /*max_block*/)
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    max_step_ = static_cast<float>(1.0 / (edge_seconds * rate_));
    reset();
}

void TremoloEffect::reset() noexcept
{
    depth_ = depth_target_;
    anchor_beat_ = 0.0;
    free_phase_ = 0.0;
    gain_[0] = 1.0f;
    gain_[1] = 1.0f;
    primed_ = false;
}

void TremoloEffect::set_params(const EffectParams& params) noexcept
{
    const auto& v = params.values;
    free_ = index_param(v[rate_mode], 2, 0) == 1;
    cycle_beats_ = cycle_beats(index_param(v[division], division_count, 2), index_param(v[feel], feel_count, 0));
    hz_ = static_cast<double>(clamp_param(v[free_hz], min_hz, max_hz, 4.0f));
    depth_target_ = clamp_param(v[depth], 0.0f, 1.0f, 0.5f);
    shape_ = index_param(v[shape], shape_count, sine);
    stereo_ = static_cast<double>(clamp_param(v[stereo_phase], 0.0f, max_stereo_degrees, 0.0f)) / 360.0;
    retrigger_ = index_param(v[on_scene_launch], 2, 1) == 1;
}

void TremoloEffect::restart() noexcept
{
    if (!retrigger_) {
        return;
    }
    anchor_beat_ = time_.beat_position;
    free_phase_ = 0.0;
}

void TremoloEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    if (frames == 0) {
        return;
    }
    // Where the cycle is at the block's first frame, and how far it moves
    // per frame.
    double start = 0.0;
    double step = 0.0;
    if (free_) {
        start = free_phase_;
        step = hz_ / rate_;
        free_phase_ = wrap(free_phase_ + step * static_cast<double>(frames));
    } else {
        start = wrap((time_.beat_position - anchor_beat_) / cycle_beats_);
        step = time_.beats_per_frame / cycle_beats_;
    }
    if (!primed_) {
        depth_ = depth_target_;
    }
    const float d0 = depth_;
    const float d1 = depth_target_;
    depth_ = d1;
    if (d0 == 0.0f && d1 == 0.0f && gain_[0] == 1.0f && gain_[1] == 1.0f) {
        primed_ = true;
        return; // depth 0, settled: exactly as it is
    }

    const float ramp = (d1 - d0) / static_cast<float>(frames);
    for (std::uint32_t i = 0; i < frames; ++i) {
        const double p = start + step * static_cast<double>(i);
        const float d = i + 1 == frames ? d1 : d0 + ramp * static_cast<float>(i + 1);
        const float target_l = 1.0f - d * (1.0f - level(shape_, p));
        const float target_r = stereo_ == 0.0 ? target_l : 1.0f - d * (1.0f - level(shape_, p + stereo_));
        if (primed_) {
            gain_[0] = slew(gain_[0], target_l, max_step_);
            gain_[1] = slew(gain_[1], target_r, max_step_);
        } else {
            gain_[0] = target_l;
            gain_[1] = target_r;
            primed_ = true;
        }
        left[i] *= gain_[0];
        right[i] *= gain_[1];
    }
}

void TremoloEffect::copy_state_from(const Effect& other) noexcept
{
    const auto& o = static_cast<const TremoloEffect&>(other);
    depth_ = o.depth_;
    anchor_beat_ = o.anchor_beat_;
    free_phase_ = o.free_phase_;
    gain_[0] = o.gain_[0];
    gain_[1] = o.gain_[1];
    primed_ = o.primed_;
    time_ = o.time_;
}

} // namespace pun::engine
