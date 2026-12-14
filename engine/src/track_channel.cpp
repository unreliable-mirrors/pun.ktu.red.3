// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/track_channel.hpp>

#include <pun/engine/mod_params.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace pun::engine {

void GainRamp::start(float to, std::uint32_t frames) noexcept
{
    if (to == target) {
        return; // already going there (or there)
    }
    target = to;
    frames = std::max<std::uint32_t>(frames, 1);
    step = (target - gain) / static_cast<float>(frames);
    left = frames;
}

void GainRamp::skip(std::uint32_t frames) noexcept
{
    if (left == 0) {
        return;
    }
    if (frames >= left) {
        left = 0;
        gain = target;
        return;
    }
    left -= frames;
    gain = target - step * static_cast<float>(left);
}

PanGains pan_gains(float pan) noexcept
{
    if (!(pan == pan)) { // NaN: centre
        pan = 0.0f;
    }
    pan = std::clamp(pan, -1.0f, 1.0f);
    if (pan == 0.0f) {
        return {1.0f, 1.0f}; // exactly unity: the default mix stays bit-identical
    }
    constexpr double quarter_pi = 0.78539816339744830962;
    constexpr double sqrt2 = 1.41421356237309504880;
    const double theta = (static_cast<double>(pan) + 1.0) * quarter_pi;
    return {static_cast<float>(sqrt2 * std::cos(theta)), static_cast<float>(sqrt2 * std::sin(theta))};
}

float level_gain(float db) noexcept
{
    if (!(db > -std::numeric_limits<float>::infinity())) { // -inf or NaN
        return 0.0f;
    }
    db = std::min(db, track_level_max_db);
    if (db == 0.0f) {
        return 1.0f;
    }
    return static_cast<float>(std::pow(10.0, static_cast<double>(db) / 20.0));
}

void PeakMeter::add(const float* l, const float* r, std::uint32_t frames) noexcept
{
    float pl = left;
    float pr = right;
    for (std::uint32_t i = 0; i < frames; ++i) {
        const float a = std::fabs(l[i]);
        const float b = std::fabs(r[i]);
        pl = a > pl ? a : pl;
        pr = b > pr ? b : pr;
    }
    left = pl;
    right = pr;
}

bool TrackChannel::set_level_db(float db) noexcept
{
    if (db != db) {
        return false;
    }
    level_db_.store(std::min(db, track_level_max_db), std::memory_order_relaxed);
    level_unit_.store(mod_to_unit(channel_level_spec, db), std::memory_order_relaxed);
    return true;
}

bool TrackChannel::set_pan(float pan) noexcept
{
    if (pan != pan) {
        return false;
    }
    pan_.store(std::clamp(pan, -1.0f, 1.0f), std::memory_order_relaxed);
    pan_unit_.store(mod_to_unit(channel_pan_spec, pan), std::memory_order_relaxed);
    return true;
}

PanGains TrackChannel::target_gains() const noexcept
{
    if (seen_mute_ || seen_solo_cut_) {
        return {0.0f, 0.0f};
    }
    const float level = level_gain(seen_db_);
    const PanGains pan = pan_gains(seen_pan_);
    return {level * pan.left, level * pan.right};
}

void TrackChannel::prepare(std::uint32_t ramp_frames, float level_db, float pan) noexcept
{
    ramp_frames_ = std::max<std::uint32_t>(ramp_frames, 1);
    seen_db_ = level_db;
    seen_pan_ = pan;
    seen_mute_ = muted();
    seen_solo_cut_ = solo_cut_;
    const PanGains g = target_gains();
    gain_[0] = target_[0] = g.left;
    gain_[1] = target_[1] = g.right;
    step_[0] = step_[1] = 0.0f;
    ramp_left_ = 0;
    meter.reset();
}

void TrackChannel::begin_block(float db, float pan) noexcept
{
    const bool mute = muted();
    if (db == seen_db_ && pan == seen_pan_ && mute == seen_mute_ && solo_cut_ == seen_solo_cut_) {
        return;
    }
    seen_db_ = db;
    seen_pan_ = pan;
    seen_mute_ = mute;
    seen_solo_cut_ = solo_cut_;
    const PanGains g = target_gains();
    if (g.left == target_[0] && g.right == target_[1]) {
        return; // e.g. a level change while muted
    }
    target_[0] = g.left;
    target_[1] = g.right;
    // A ramp from where the gains are now, so a move during a ramp glides on.
    const float frames = static_cast<float>(ramp_frames_);
    step_[0] = (target_[0] - gain_[0]) / frames;
    step_[1] = (target_[1] - gain_[1]) / frames;
    ramp_left_ = ramp_frames_;
}

void TrackChannel::skip(std::uint32_t frames) noexcept
{
    if (ramp_left_ == 0) {
        return;
    }
    if (frames >= ramp_left_) {
        ramp_left_ = 0;
        gain_[0] = target_[0];
        gain_[1] = target_[1];
        return;
    }
    ramp_left_ -= frames;
    gain_[0] = target_[0] - step_[0] * static_cast<float>(ramp_left_);
    gain_[1] = target_[1] - step_[1] * static_cast<float>(ramp_left_);
}

void TrackChannel::mix_into(const float* bus_left, const float* bus_right, float* main_left, float* main_right,
                            std::uint32_t frames) noexcept
{
    std::uint32_t i = 0;
    float pl = meter.left;
    float pr = meter.right;
    if (ramp_left_ > 0) {
        const std::uint32_t n = std::min(frames, ramp_left_);
        float gl = gain_[0];
        float gr = gain_[1];
        for (; i < n; ++i) {
            // From the target back, so the ramp lands on it exactly and
            // rounding doesn't build up over its frames.
            const auto left = static_cast<float>(--ramp_left_);
            gl = target_[0] - step_[0] * left;
            gr = target_[1] - step_[1] * left;
            const float l = bus_left[i] * gl;
            const float r = bus_right[i] * gr;
            main_left[i] += l;
            main_right[i] += r;
            pl = std::max(pl, std::fabs(l));
            pr = std::max(pr, std::fabs(r));
        }
        gain_[0] = gl;
        gain_[1] = gr;
    }
    if (i < frames) {
        const float gl = gain_[0];
        const float gr = gain_[1];
        if (gl == 1.0f && gr == 1.0f) {
            for (std::uint32_t k = i; k < frames; ++k) {
                main_left[k] += bus_left[k];
                main_right[k] += bus_right[k];
                pl = std::max(pl, std::fabs(bus_left[k]));
                pr = std::max(pr, std::fabs(bus_right[k]));
            }
        } else if (gl != 0.0f || gr != 0.0f) {
            for (std::uint32_t k = i; k < frames; ++k) {
                const float l = bus_left[k] * gl;
                const float r = bus_right[k] * gr;
                main_left[k] += l;
                main_right[k] += r;
                pl = std::max(pl, std::fabs(l));
                pr = std::max(pr, std::fabs(r));
            }
        }
    }
    meter.left = pl;
    meter.right = pr;
}

void TrackChannel::apply(float* bus_left, float* bus_right, std::uint32_t frames) noexcept
{
    std::uint32_t i = 0;
    float pl = meter.left;
    float pr = meter.right;
    if (ramp_left_ > 0) {
        const std::uint32_t n = std::min(frames, ramp_left_);
        float gl = gain_[0];
        float gr = gain_[1];
        for (; i < n; ++i) {
            const auto left = static_cast<float>(--ramp_left_);
            gl = target_[0] - step_[0] * left;
            gr = target_[1] - step_[1] * left;
            bus_left[i] *= gl;
            bus_right[i] *= gr;
            pl = std::max(pl, std::fabs(bus_left[i]));
            pr = std::max(pr, std::fabs(bus_right[i]));
        }
        gain_[0] = gl;
        gain_[1] = gr;
    }
    if (i < frames) {
        const float gl = gain_[0];
        const float gr = gain_[1];
        if (gl == 0.0f && gr == 0.0f) {
            std::fill(bus_left + i, bus_left + frames, 0.0f);
            std::fill(bus_right + i, bus_right + frames, 0.0f);
        } else if (gl == 1.0f && gr == 1.0f) {
            PeakMeter m{pl, pr};
            m.add(bus_left + i, bus_right + i, frames - i);
            pl = m.left;
            pr = m.right;
        } else {
            for (std::uint32_t k = i; k < frames; ++k) {
                bus_left[k] *= gl;
                bus_right[k] *= gr;
                pl = std::max(pl, std::fabs(bus_left[k]));
                pr = std::max(pr, std::fabs(bus_right[k]));
            }
        }
    }
    meter.left = pl;
    meter.right = pr;
}

void CueRoute::prepare(std::uint32_t ramp_frames, bool to_cue) noexcept
{
    ramp_frames_ = std::max<std::uint32_t>(ramp_frames, 1);
    gain_ = target_ = to_cue ? 1.0f : 0.0f;
    step_ = 0.0f;
    ramp_left_ = 0;
}

void CueRoute::begin_block(bool to_cue, bool at_once) noexcept
{
    const float target = to_cue ? 1.0f : 0.0f;
    if (at_once) {
        gain_ = target_ = target;
        step_ = 0.0f;
        ramp_left_ = 0;
        return;
    }
    if (target == target_) {
        return;
    }
    target_ = target;
    step_ = (target_ - gain_) / static_cast<float>(ramp_frames_);
    ramp_left_ = ramp_frames_;
}

void CueRoute::skip(std::uint32_t frames) noexcept
{
    if (ramp_left_ == 0) {
        return;
    }
    if (frames >= ramp_left_) {
        ramp_left_ = 0;
        gain_ = target_;
        return;
    }
    ramp_left_ -= frames;
    gain_ = target_ - step_ * static_cast<float>(ramp_left_);
}

void CueRoute::split(const float* in_left, const float* in_right, float* main_left, float* main_right,
                     float* cue_left, float* cue_right, std::uint32_t frames) noexcept
{
    std::uint32_t i = 0;
    if (ramp_left_ > 0) {
        const std::uint32_t n = std::min(frames, ramp_left_);
        float g = gain_;
        for (; i < n; ++i) {
            g = target_ - step_ * static_cast<float>(--ramp_left_); // lands on the target exactly
            main_left[i] += in_left[i] * (1.0f - g);
            main_right[i] += in_right[i] * (1.0f - g);
            cue_left[i] += in_left[i] * g;
            cue_right[i] += in_right[i] * g;
        }
        gain_ = g;
    }
    if (i >= frames) {
        return;
    }
    if (gain_ == 1.0f) {
        for (std::uint32_t k = i; k < frames; ++k) {
            cue_left[k] += in_left[k];
            cue_right[k] += in_right[k];
        }
    } else if (gain_ == 0.0f) {
        for (std::uint32_t k = i; k < frames; ++k) {
            main_left[k] += in_left[k];
            main_right[k] += in_right[k];
        }
    } else { // not reached: a settled route is at 0 or 1
        const float g = gain_;
        for (std::uint32_t k = i; k < frames; ++k) {
            main_left[k] += in_left[k] * (1.0f - g);
            main_right[k] += in_right[k] * (1.0f - g);
            cue_left[k] += in_left[k] * g;
            cue_right[k] += in_right[k] * g;
        }
    }
}

} // namespace pun::engine
