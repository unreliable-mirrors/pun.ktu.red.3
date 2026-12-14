// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/gate_effect.hpp>

#include <pun/engine/track_compressor.hpp> // comp_gr_meter_floor_db

#include <algorithm>
#include <cmath>

namespace pun::engine {

namespace {

double from_db(double db) noexcept
{
    return std::pow(10.0, db / 20.0);
}

} // namespace

GateEffect::GateEffect() noexcept : seen_(default_effect_params(EffectType::gate))
{
    range_.jump(seen_.values[range]);
}

void GateEffect::prepare(double sample_rate, std::uint32_t max_block)
{
    rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    max_block_ = max_block;
    for (auto& b : key_buffer_) {
        b.assign(max_block, 0.0f);
    }
    hpf_.set_rate(rate_);
    reset();
}

void GateEffect::reset() noexcept
{
    hpf_.reset();
    key_left_ = nullptr;
    key_right_ = nullptr;
    open_ = false;
    since_ = 0;
    primed_ = false;
    set_params(seen_); // closed, at the settings as they are
    primed_ = false;
}

void GateEffect::set_params(const EffectParams& params) noexcept
{
    const auto take = [&](std::size_t i, float lo, float hi) noexcept {
        if (!std::isnan(params.values[i])) {
            seen_.values[i] = std::clamp(params.values[i], lo, hi);
        }
        return static_cast<double>(seen_.values[i]);
    };
    const double threshold_db = take(threshold, min_db, 0.0f);
    const double attack_ms = take(attack, min_attack_ms, max_attack_ms);
    const double hold_ms = take(hold, 0.0f, max_hold_ms);
    const double release_ms = take(release, min_release_ms, max_release_ms);
    const double range_db = take(range, min_db, 0.0f);
    if (!std::isnan(params.values[key])) {
        seen_.values[key] = params.values[key];
        key_ = effect_key_source(EffectType::gate, params.values[key]);
    }
    hpf_.set(static_cast<float>(take(key_hpf, KeyHighPass::off_hz, KeyHighPass::max_hz)));

    open_at_ = static_cast<float>(from_db(threshold_db));
    stay_at_ = static_cast<float>(from_db(threshold_db - static_cast<double>(hysteresis_db)));
    const double per_ms = rate_ / 1000.0;
    hold_frames_ = static_cast<std::uint32_t>(std::lround((detector_ms + hold_ms) * per_ms));
    up_ = (1.0 - from_db(range_db)) / std::max(1.0, attack_ms * per_ms);
    down_ = from_db(range_db / std::max(1.0, release_ms * per_ms));
    if (!primed_) { // after reset: closed, no ramp
        range_.jump(static_cast<float>(range_db));
        gain_ = from_db(range_db);
        gain_min_ = gain_;
        primed_ = true;
    } else {
        range_.go(static_cast<float>(range_db), static_cast<std::uint32_t>(std::lround(ramp_seconds * rate_)));
    }
}

void GateEffect::set_key(const float* left, const float* right) noexcept
{
    const bool given = left != nullptr && right != nullptr;
    key_left_ = given ? left : nullptr;
    key_right_ = given ? right : nullptr;
}

void GateEffect::run(float* left, float* right, const float* key_l, const float* key_r, std::uint32_t frames) noexcept
{
    const bool ramping = !range_.settled();
    double closed = from_db(static_cast<double>(range_.target));
    for (std::uint32_t i = 0; i < frames; ++i) {
        const float level = std::max(std::fabs(key_l[i]), std::fabs(key_r[i]));
        if (level >= (open_ ? stay_at_ : open_at_)) {
            open_ = true;
            since_ = 0;
        } else if (open_ && ++since_ > hold_frames_) {
            open_ = false;
        }
        if (ramping) {
            closed = from_db(static_cast<double>(range_.at(i)));
        }
        if (!open_) {
            gain_ = std::max(gain_ * down_, closed);
        } else if (gain_ < 1.0) {
            gain_ = std::min(std::max(gain_, closed) + up_, 1.0);
        }
        gain_min_ = std::min(gain_min_, gain_);
        const auto g = static_cast<float>(gain_); // 1: the input bit for bit
        left[i] *= g;
        right[i] *= g;
    }
    range_.advance(frames);
}

void GateEffect::process(float* left, float* right, std::uint32_t frames) noexcept
{
    // The key for this call only (set_key), else the input itself (SELF;
    // read per frame before the gain is applied).
    const float* const key_l = key_left_ != nullptr ? key_left_ : left;
    const float* const key_r = key_right_ != nullptr ? key_right_ : right;
    key_left_ = nullptr;
    key_right_ = nullptr;
    if (!hpf_.on() || max_block_ == 0) {
        run(left, right, key_l, key_r, frames);
        return;
    }
    // KEY HPF: the key, filtered, into the effect's own buffers (in pieces
    // of at most max_block).
    float* const fl = key_buffer_[0].data();
    float* const fr = key_buffer_[1].data();
    for (std::uint32_t at = 0; at < frames;) {
        const std::uint32_t n = std::min(frames - at, max_block_);
        hpf_.process(key_l + at, fl, 0, n);
        hpf_.process(key_r + at, fr, 1, n);
        run(left + at, right + at, fl, fr, n);
        at += n;
    }
}

void GateEffect::copy_state_from(const Effect& other) noexcept
{
    const auto& o = static_cast<const GateEffect&>(other);
    seen_ = o.seen_;
    open_at_ = o.open_at_;
    stay_at_ = o.stay_at_;
    hold_frames_ = o.hold_frames_;
    up_ = o.up_;
    down_ = o.down_;
    key_ = o.key_;
    hpf_ = o.hpf_;
    range_ = o.range_;
    primed_ = o.primed_;
    open_ = o.open_;
    since_ = o.since_;
    gain_ = o.gain_;
    gain_min_ = o.gain_min_;
}

bool GateEffect::take_gr_meter(float& max_db, float& now_db) noexcept
{
    const auto reduction = [](double gain) noexcept {
        const auto db = static_cast<float>(-20.0 * std::log10(gain)); // gain >= RANGE's 1e-4
        return db > comp_gr_meter_floor_db ? db : 0.0f;
    };
    max_db = reduction(gain_min_);
    now_db = reduction(gain_);
    gain_min_ = gain_;
    return true;
}

} // namespace pun::engine
