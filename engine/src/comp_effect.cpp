// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/comp_effect.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

int CompEffect::key_track(const EffectParams& params) noexcept
{
    return effect_key_source(EffectType::comp, params.values[key]);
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
    hpf_.set_rate(rate_);
    reset();
}

void CompEffect::reset() noexcept
{
    // The settings as they are, no ramps, no reduction (the channel COMP
    // turned on from fully off).
    comp_.prepare(rate_, static_cast<std::uint32_t>(std::lround(ramp_seconds * rate_)));
    hpf_.reset();
    key_left_ = nullptr;
    key_right_ = nullptr;
    primed_ = false;
}

void CompEffect::set_params(const EffectParams& params) noexcept
{
    for (std::size_t i = 0; i < comp_param_count; ++i) {
        (void)comp_.set_param(static_cast<CompParam>(i), params.values[i]); // clamped; NaN refused (kept)
    }
    if (!std::isnan(params.values[key])) {
        key_ = key_track(params);
    }
    hpf_.set(params.values[key_hpf]); // clamped; NaN keeps it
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

void CompEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    // The key for this call only (set_key), else the input itself (SELF).
    const float* key_l = key_left_;
    const float* key_r = key_right_;
    key_left_ = nullptr;
    key_right_ = nullptr;
    if (!hpf_.on() || max_block_ == 0) {
        comp_.process(left, right, frames, true, nullptr, key_l, key_r);
        return;
    }
    // KEY HPF: the key, filtered, into the effect's own buffers (in pieces
    // of at most max_block).
    float* const fl = key_buffer_[0].data();
    float* const fr = key_buffer_[1].data();
    for (std::uint32_t at = 0; at < frames;) {
        const std::uint32_t n = std::min(frames - at, max_block_);
        hpf_.process((key_l != nullptr ? key_l : left) + at, fl, 0, n);
        hpf_.process((key_r != nullptr ? key_r : right) + at, fr, 1, n);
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
}

bool CompEffect::take_gr_meter(float& max_db, float& now_db) noexcept
{
    (void)comp_.take_meter(max_db, now_db); // 0 / 0 below the meter's floor; the chain decides what to post
    return true;
}

} // namespace pun::engine
