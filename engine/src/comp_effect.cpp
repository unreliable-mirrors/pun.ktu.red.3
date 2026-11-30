// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/comp_effect.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

namespace {

constexpr double pi = 3.14159265358979323846;
constexpr double butterworth_k = 1.41421356237309504880; // 1 / Q, Q = 1 / sqrt2

} // namespace

int CompEffect::key_track(const EffectParams& params) noexcept
{
    const float v = params.values[key];
    if (!std::isfinite(v)) {
        return key_self;
    }
    return static_cast<int>(std::clamp(std::lround(v), 0L, static_cast<long>(max_key_track)));
}

CompEffect::CompEffect() noexcept
{
    (void)comp_.set_param(CompParam::release, default_release_ms);
    comp_.set_on(true);
}

void CompEffect::prepare(double sample_rate, std::uint32_t max_block)
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    max_block_ = max_block;
    for (auto& b : key_buffer_) {
        b.assign(max_block, 0.0f);
    }
    if (hpf_) {
        const float hz = hpf_hz_;
        hpf_ = false;
        set_hpf(hz); // the coefficients for the new rate
    }
    reset();
}

void CompEffect::reset() noexcept
{
    // The settings as they are, no ramps, no reduction (the channel COMP
    // turned on from fully off).
    comp_.prepare(rate_, static_cast<std::uint32_t>(std::lround(ramp_seconds * rate_)));
    for (auto& side : ic_) {
        side[0] = 0.0;
        side[1] = 0.0;
    }
    key_left_ = nullptr;
    key_right_ = nullptr;
    primed_ = false;
}

void CompEffect::set_hpf(float hz) noexcept
{
    if (!hpf_on(hz)) {
        hpf_ = false;
        hpf_hz_ = hpf_off_hz;
        return;
    }
    if (!hpf_) { // switched on: from silence
        for (auto& side : ic_) {
            side[0] = 0.0;
            side[1] = 0.0;
        }
    } else if (hz == hpf_hz_) {
        return;
    }
    hpf_ = true;
    hpf_hz_ = hz;
    const double f = std::min(static_cast<double>(hz), 0.49 * rate_);
    const double g = std::tan(pi * f / rate_);
    a1_ = 1.0 / (1.0 + g * (g + butterworth_k));
    a2_ = g * a1_;
    a3_ = g * a2_;
}

void CompEffect::set_params(const EffectParams& params) noexcept
{
    for (std::size_t i = 0; i < comp_param_count; ++i) {
        (void)comp_.set_param(static_cast<CompParam>(i), params.values[i]); // clamped; NaN refused (kept)
    }
    if (!std::isnan(params.values[key])) {
        key_ = key_track(params);
    }
    const float hz = params.values[key_hpf];
    if (!std::isnan(hz)) {
        set_hpf(std::clamp(hz, hpf_off_hz, max_hpf_hz));
    }
    if (!primed_) { // after reset: start at these settings, no ramps
        comp_.prepare(rate_, static_cast<std::uint32_t>(std::lround(ramp_seconds * rate_)));
        primed_ = true;
    }
}

void CompEffect::set_key(const float* left, const float* right) noexcept
{
    if (left != nullptr && right != nullptr) {
        key_left_ = left;
        key_right_ = right;
    } else {
        key_left_ = nullptr;
        key_right_ = nullptr;
    }
}

void CompEffect::filter_key(const float* in, float* out, int side, std::uint32_t frames) noexcept
{
    double ic1 = ic_[side][0];
    double ic2 = ic_[side][1];
    const double a1 = a1_;
    const double a2 = a2_;
    const double a3 = a3_;
    for (std::uint32_t i = 0; i < frames; ++i) {
        const double x = in[i];
        const double v3 = x - ic2;
        const double v1 = a1 * ic1 + a2 * v3;
        const double v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0 * v1 - ic1;
        ic2 = 2.0 * v2 - ic2;
        out[i] = static_cast<float>(x - butterworth_k * v1 - v2);
    }
    ic_[side][0] = ic1;
    ic_[side][1] = ic2;
}

void CompEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    // The key for this call only (set_key), else the input itself (SELF).
    const float* key_l = key_left_;
    const float* key_r = key_right_;
    key_left_ = nullptr;
    key_right_ = nullptr;
    if (!hpf_ || max_block_ == 0) {
        comp_.process(left, right, frames, true, nullptr, key_l, key_r);
        return;
    }
    // KEY HPF: the key, filtered, into the effect's own buffers (in pieces
    // of at most max_block).
    float* const fl = key_buffer_[0].data();
    float* const fr = key_buffer_[1].data();
    for (std::uint32_t at = 0; at < frames;) {
        const std::uint32_t n = std::min(frames - at, max_block_);
        filter_key((key_l != nullptr ? key_l : left) + at, fl, 0, n);
        filter_key((key_r != nullptr ? key_r : right) + at, fr, 1, n);
        comp_.process(left + at, right + at, n, true, nullptr, fl, fr);
        at += n;
    }
}

std::uint32_t CompEffect::tail_frames() const noexcept
{
    // Running while it reduces, so the reduction (and the GR meter) falls
    // back once the input stops.
    return comp_.gain_reduction_db() > comp_gr_meter_floor_db ? endless_tail : 0;
}

void CompEffect::copy_state_from(const Effect& other) noexcept
{
    const auto& o = static_cast<const CompEffect&>(other);
    comp_.copy_state_from(o.comp_);
    primed_ = o.primed_;
    key_ = o.key_;
    hpf_ = o.hpf_;
    hpf_hz_ = o.hpf_hz_;
    a1_ = o.a1_;
    a2_ = o.a2_;
    a3_ = o.a3_;
    for (int s = 0; s < 2; ++s) {
        ic_[s][0] = o.ic_[s][0];
        ic_[s][1] = o.ic_[s][1];
    }
}

bool CompEffect::take_gr_meter(float& max_db, float& now_db) noexcept
{
    (void)comp_.take_meter(max_db, now_db); // 0 / 0 below the meter's floor; the chain decides what to post
    return true;
}

} // namespace pun::engine
