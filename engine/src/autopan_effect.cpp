// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// AUTOPAN (issue #214, ADR 0244): an LFO moves the sound from side to side,
// rotating its stereo image. See AutopanEffect in effect.hpp.

#include <pun/engine/effect.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

namespace {

constexpr double two_pi = 6.283185307179586476925286766559;

// sin(x pi / 2) for x in 0..1: its Taylor series to x^11 (error below 3e-9,
// so float-exact in practice); exactly 0 at 0.
float sin_quarter(float x) noexcept
{
    constexpr float a1 = 1.5707963267948966f;
    constexpr float a3 = -0.64596409750624625f;
    constexpr float a5 = 0.079692626246167045f;
    constexpr float a7 = -0.0046817541353186881f;
    constexpr float a9 = 0.00016044118478735982f;
    constexpr float a11 = -3.5988432352120853e-6f;
    const float x2 = x * x;
    return x * (a1 + x2 * (a3 + x2 * (a5 + x2 * (a7 + x2 * (a9 + x2 * a11)))));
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

// One frame of the slew limit: `p` moves toward `target` by at most `step`.
float slew(float p, float target, float step) noexcept
{
    const float d = target - p;
    return d > step ? p + step : d < -step ? p - step : target;
}

// RANDOM's raised cosine from `from` to `to` at `frac` (0..1) of the cycle:
// 0.5 - 0.5 cos(pi frac) = sin^2(frac pi / 2).
float glide(float from, float to, float frac) noexcept
{
    const float s = sin_quarter(frac);
    return from + (to - from) * (s * s);
}

} // namespace

double AutopanEffect::cycle_beats(int division_index, int feel_index, std::uint32_t beats_per_bar) noexcept
{
    // 4 BARS, 2 BARS, 1 BAR: that many bars of the meter (ADR 0323; 16, 8 and
    // 4 beats in 4/4, 12, 6 and 3 in 3/4); 1/2 = 2 beats, ... 1/32 = 0.125.
    const int d = division_index < 0 ? 0 : division_index >= division_count ? division_count - 1 : division_index;
    const double bar = static_cast<double>(beats_per_bar > 0 ? beats_per_bar : 4u);
    const double straight = d <= 2 ? bar * static_cast<double>(4 >> d) : 16.0 / static_cast<double>(1 << d);
    switch (feel_index) {
    case 1: return straight * 2.0 / 3.0; // triplet
    case 2: return straight * 1.5;       // dotted
    default: return straight;
    }
}

const char* AutopanEffect::division_name(int division_index, int feel_index) noexcept
{
    static constexpr const char* names[division_count][feel_count] = {
        {"4 BARS", "4 BARS T", "4 BARS D"}, {"2 BARS", "2 BARS T", "2 BARS D"}, {"1 BAR", "1 BAR T", "1 BAR D"},
        {"1/2", "1/2T", "1/2D"},           {"1/4", "1/4T", "1/4D"},           {"1/8", "1/8T", "1/8D"},
        {"1/16", "1/16T", "1/16D"},        {"1/32", "1/32T", "1/32D"},
    };
    if (division_index < 0 || division_index >= division_count || feel_index < 0 || feel_index >= feel_count) {
        return "?";
    }
    return names[division_index][feel_index];
}

float AutopanEffect::shape_value(int shape_index, double at) noexcept
{
    const double p = at - std::floor(at);
    switch (shape_index) {
    case triangle: { // 0 at 0, +1 at 1/4, 0 at 1/2, -1 at 3/4
        double u = p + 0.25;
        u -= std::floor(u);
        return static_cast<float>(1.0 - std::fabs(4.0 * u - 2.0));
    }
    case square: return p < 0.5 ? 1.0f : -1.0f;
    case saw_up: return static_cast<float>(2.0 * p - 1.0);
    case saw_down: return static_cast<float>(1.0 - 2.0 * p);
    default: return static_cast<float>(std::sin(two_pi * p)); // sine (RANDOM has no fixed shape)
    }
}

float AutopanEffect::random_target(std::uint64_t seed, std::int64_t n) noexcept
{
    std::uint64_t z = seed + static_cast<std::uint64_t>(n) * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    // 24 bits: -1 .. 1 - 2^-23.
    return static_cast<float>(z >> 40) * (2.0f / 16777216.0f) - 1.0f;
}

float AutopanEffect::random_position(std::uint64_t seed, double at) noexcept
{
    const double cycle = std::floor(at);
    const auto n = static_cast<std::int64_t>(cycle);
    return glide(random_target(seed, n - 1), random_target(seed, n), static_cast<float>(at - cycle));
}

std::array<float, 4> AutopanEffect::pan_matrix(float p) noexcept
{
    // w = 1 - q: the near side's input sits at its own side (p + w = 1 for
    // p >= 0), the far side's at 2p - 1, i.e. cos(q pi/2) of it on its side
    // and sin(q pi/2) on the near side. Mono: g^2 (c^2 + (1 + s)^2) = 2.
    const float a = std::fabs(p);
    if (!(a > 0.0f)) {
        return {1.0f, 0.0f, 0.0f, 1.0f};
    }
    const float q = a > 1.0f ? 1.0f : a;
    const float s = sin_quarter(q);
    const float c = sin_quarter(1.0f - q);
    const float g = 1.0f / std::sqrt(1.0f + s);
    if (p > 0.0f) {
        return {g * c, 0.0f, g * s, g}; // the left input moves right
    }
    return {g, g * s, 0.0f, g * c}; // the right input moves left
}

void AutopanEffect::prepare(double sample_rate, std::uint32_t /*max_block*/)
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    max_step_ = static_cast<float>(2.0 / (edge_seconds * rate_));
    reset();
}

void AutopanEffect::reset() noexcept
{
    depth_ = depth_target_;
    anchor_beat_ = 0.0;
    free_pos_ = 0.0;
    pos_ = 0.0f;
    primed_ = false;
    follower_.stop();
    random_valid_ = false;
}

void AutopanEffect::set_params(const EffectParams& params) noexcept
{
    const auto& v = params.values;
    const int mode = index_param(v[rate_mode], rate_mode_count, 0);
    free_ = mode == 1;
    mod_ = mode == rate_mod;
    division_ = index_param(v[division], division_count, default_division);
    feel_ = index_param(v[feel], feel_count, 0);
    hz_ = static_cast<double>(clamp_param(v[free_hz], min_hz, max_hz, default_hz));
    depth_target_ = clamp_param(v[depth], 0.0f, 1.0f, 0.5f);
    shape_ = index_param(v[shape], shape_count, sine);
    phase_ = static_cast<double>(clamp_param(v[phase], 0.0f, max_phase_degrees, 0.0f)) / 360.0;
    retrigger_ = index_param(v[on_scene_launch], 2, 1) == 1;
}

void AutopanEffect::restart() noexcept
{
    if (!retrigger_) {
        return;
    }
    anchor_beat_ = time_.beat_position;
    free_pos_ = 0.0;
    random_valid_ = false;
}

void AutopanEffect::follow(const float* source, float* left, float* right, std::uint32_t frames) noexcept
{
    if (!primed_) {
        depth_ = depth_target_;
    }
    const float d0 = depth_;
    const float d1 = depth_target_;
    depth_ = d1;
    if (d0 == 0.0f && d1 == 0.0f && pos_ == 0.0f) {
        primed_ = true;
        follower_.stop();
        return; // depth 0, settled in the centre: exactly as it is
    }

    const float ramp = (d1 - d0) / static_cast<float>(frames);
    float last = pos_;
    std::array<float, 4> m = pan_matrix(pos_);
    for (std::uint32_t i = 0; i < frames; ++i) {
        if (i % rate_source_span == 0) {
            const float v = source != nullptr ? source[i / rate_source_span] : rate_source_none;
            follower_.go(v >= 0.0f ? v : 0.5f); // no source: the centre
        }
        const float d = i + 1 == frames ? d1 : d0 + ramp * static_cast<float>(i + 1);
        const float target = d * (2.0f * follower_.next() - 1.0f);
        if (primed_) {
            pos_ = slew(pos_, target, max_step_);
        } else {
            pos_ = target;
            primed_ = true;
        }
        if (pos_ != last) {
            m = pan_matrix(pos_);
            last = pos_;
        }
        const float l = left[i];
        const float r = right[i];
        left[i] = m[0] * l + m[1] * r;
        right[i] = m[2] * l + m[3] * r;
    }
}

void AutopanEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    const float* const source = source_;
    source_ = nullptr; // this call's only
    if (frames == 0) {
        return;
    }
    if (mod_) {
        follow(source, left, right, frames);
        return;
    }
    follower_.stop();
    // Where the cycle is at the block's first frame (unwrapped: RANDOM counts
    // the cycles), and how far it moves per frame.
    double start = 0.0;
    double step = 0.0;
    if (free_) {
        step = hz_ / rate_;
        start = free_pos_ + phase_;
        free_pos_ += step * static_cast<double>(frames);
    } else {
        // ADR 0323: the rates in bars follow the meter, and the cycles count
        // from where it started (or a later restart), so they meet its bar lines.
        const double cycle = cycle_beats(division_, feel_, time_.beats_per_bar);
        const double origin = std::max(anchor_beat_, time_.meter_beat);
        start = (time_.beat_position - origin) / cycle + phase_;
        step = time_.beats_per_frame / cycle;
    }
    if (!primed_) {
        depth_ = depth_target_;
    }
    const float d0 = depth_;
    const float d1 = depth_target_;
    depth_ = d1;
    if (d0 == 0.0f && d1 == 0.0f && pos_ == 0.0f) {
        primed_ = true;
        return; // depth 0, settled in the centre: exactly as it is
    }

    const float ramp = (d1 - d0) / static_cast<float>(frames);
    float last = pos_;
    std::array<float, 4> m = pan_matrix(pos_);
    for (std::uint32_t i = 0; i < frames; ++i) {
        const double phi = start + step * static_cast<double>(i);
        const float d = i + 1 == frames ? d1 : d0 + ramp * static_cast<float>(i + 1);
        float shaped = 0.0f;
        if (shape_ == random) {
            const double cycle = std::floor(phi);
            const auto n = static_cast<std::int64_t>(cycle);
            if (!random_valid_ || n != random_cycle_) {
                // The next cycle along reuses the last target as its start.
                random_from_ = random_valid_ && n == random_cycle_ + 1 ? random_to_ : random_target(seed_, n - 1);
                random_to_ = random_target(seed_, n);
                random_cycle_ = n;
                random_valid_ = true;
            }
            shaped = glide(random_from_, random_to_, static_cast<float>(phi - cycle));
        } else {
            shaped = shape_value(shape_, phi);
        }
        const float target = d * shaped;
        if (primed_) {
            pos_ = slew(pos_, target, max_step_);
        } else {
            pos_ = target;
            primed_ = true;
        }
        if (pos_ != last) {
            m = pan_matrix(pos_);
            last = pos_;
        }
        const float l = left[i];
        const float r = right[i];
        left[i] = m[0] * l + m[1] * r;
        right[i] = m[2] * l + m[3] * r;
    }
}

void AutopanEffect::copy_state_from(const Effect& other) noexcept
{
    const auto& o = static_cast<const AutopanEffect&>(other);
    depth_ = o.depth_;
    anchor_beat_ = o.anchor_beat_;
    free_pos_ = o.free_pos_;
    pos_ = o.pos_;
    primed_ = o.primed_;
    follower_ = o.follower_;
    time_ = o.time_;
    seed_ = o.seed_;
    random_cycle_ = o.random_cycle_;
    random_from_ = o.random_from_;
    random_to_ = o.random_to_;
    random_valid_ = o.random_valid_;
}

} // namespace pun::engine
