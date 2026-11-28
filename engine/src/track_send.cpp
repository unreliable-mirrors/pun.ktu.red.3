// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/track_send.hpp>

#include <pun/engine/mod_params.hpp>
#include <pun/engine/track_channel.hpp>

#include <algorithm>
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

TrackSends::TrackSends() noexcept
{
    for (std::size_t s = 0; s < send_count; ++s) {
        amount_db_[s].store(-std::numeric_limits<float>::infinity(), std::memory_order_relaxed);
        tap_[s].store(static_cast<std::uint8_t>(SendTap::post), std::memory_order_relaxed);
        amount_unit_[s].store(0.0f, std::memory_order_relaxed);
        seen_db_[s] = -std::numeric_limits<float>::infinity();
        seen_tap_[s] = SendTap::post;
    }
}

bool TrackSends::set_amount_db(std::size_t send, float db) noexcept
{
    if (send >= send_count || db != db) {
        return false;
    }
    amount_db_[send].store(std::min(db, send_max_db), std::memory_order_relaxed);
    amount_unit_[send].store(mod_to_unit(send_amount_spec, db), std::memory_order_relaxed);
    return true;
}

bool TrackSends::set_tap(std::size_t send, SendTap tap) noexcept
{
    if (send >= send_count || (tap != SendTap::pre && tap != SendTap::post)) {
        return false;
    }
    tap_[send].store(static_cast<std::uint8_t>(tap), std::memory_order_relaxed);
    return true;
}

float TrackSends::amount_db(std::size_t send) const noexcept
{
    return send < send_count ? amount_db_[send].load(std::memory_order_relaxed)
                             : -std::numeric_limits<float>::infinity();
}

float TrackSends::amount_unit(std::size_t send) const noexcept
{
    return send < send_count ? amount_unit_[send].load(std::memory_order_relaxed) : 0.0f;
}

SendTap TrackSends::tap(std::size_t send) const noexcept
{
    return send < send_count ? static_cast<SendTap>(tap_[send].load(std::memory_order_relaxed)) : SendTap::post;
}

TrackSendsStatus TrackSends::status() const noexcept
{
    TrackSendsStatus s;
    for (std::size_t i = 0; i < send_count; ++i) {
        s.amount_db[i] = amount_db(i);
        s.tap[i] = tap(i);
    }
    return s;
}

float TrackSends::target(std::size_t send, SendTap tap) const noexcept
{
    if (seen_held_ || seen_tap_[send] != tap || (tap == SendTap::pre && seen_mute_)) {
        return 0.0f;
    }
    return level_gain(seen_db_[send]);
}

void TrackSends::prepare(std::uint32_t ramp_frames) noexcept
{
    ramp_frames_ = std::max<std::uint32_t>(ramp_frames, 1);
    seen_mute_ = false;
    seen_held_ = false;
    for (std::size_t s = 0; s < send_count; ++s) {
        seen_db_[s] = amount_db(s);
        seen_tap_[s] = tap(s);
        for (const SendTap t : {SendTap::post, SendTap::pre}) {
            ramp_[s][static_cast<std::size_t>(t)].jump(target(s, t));
        }
    }
}

void TrackSends::begin_block(bool mute, bool held, bool at_once, const float* effective_db) noexcept
{
    if (at_once) {
        seen_mute_ = mute;
        seen_held_ = held;
        for (std::size_t s = 0; s < send_count; ++s) {
            seen_db_[s] = effective_db != nullptr ? effective_db[s] : amount_db(s);
            seen_tap_[s] = tap(s);
            for (const SendTap t : {SendTap::post, SendTap::pre}) {
                ramp_[s][static_cast<std::size_t>(t)].jump(target(s, t));
            }
        }
        return;
    }
    bool changed = mute != seen_mute_ || held != seen_held_;
    seen_mute_ = mute;
    seen_held_ = held;
    for (std::size_t s = 0; s < send_count; ++s) {
        const float db = effective_db != nullptr ? effective_db[s] : amount_db(s);
        const SendTap t = tap(s);
        if (db != seen_db_[s] || t != seen_tap_[s]) {
            seen_db_[s] = db;
            seen_tap_[s] = t;
            changed = true;
        }
    }
    if (!changed) {
        return;
    }
    for (std::size_t s = 0; s < send_count; ++s) {
        for (const SendTap t : {SendTap::post, SendTap::pre}) {
            ramp_[s][static_cast<std::size_t>(t)].start(target(s, t), ramp_frames_);
        }
    }
}

bool TrackSends::active(SendTap tap) const noexcept
{
    const auto t = static_cast<std::size_t>(tap);
    for (std::size_t s = 0; s < send_count; ++s) {
        if (ramp_[s][t].active()) {
            return true;
        }
    }
    return false;
}

unsigned TrackSends::process(SendTap tap, const float* left, const float* right, float* const* return_left,
                             float* const* return_right, std::uint32_t frames) noexcept
{
    unsigned written = 0;
    const auto t = static_cast<std::size_t>(tap);
    for (std::size_t s = 0; s < send_count; ++s) {
        GainRamp& r = ramp_[s][t];
        if (!r.active()) {
            continue;
        }
        float* out_l = return_left[s];
        float* out_r = return_right[s];
        std::uint32_t i = 0;
        if (r.left > 0) {
            const std::uint32_t n = std::min(frames, r.left);
            float g = r.gain;
            for (; i < n; ++i) {
                // From the target back, so the ramp lands on it exactly.
                g = r.target - r.step * static_cast<float>(--r.left);
                out_l[i] += left[i] * g;
                out_r[i] += right[i] * g;
            }
            r.gain = g;
        }
        if (i < frames) {
            const float g = r.gain;
            if (g == 1.0f) {
                for (std::uint32_t k = i; k < frames; ++k) {
                    out_l[k] += left[k];
                    out_r[k] += right[k];
                }
            } else if (g != 0.0f) {
                for (std::uint32_t k = i; k < frames; ++k) {
                    out_l[k] += left[k] * g;
                    out_r[k] += right[k] * g;
                }
            }
        }
        written |= 1u << s;
    }
    return written;
}

void TrackSends::skip(SendTap tap, std::uint32_t frames) noexcept
{
    const auto t = static_cast<std::size_t>(tap);
    for (std::size_t s = 0; s < send_count; ++s) {
        ramp_[s][t].skip(frames);
    }
}

float TrackSends::gain(std::size_t send, SendTap tap) const noexcept
{
    return send < send_count ? ramp_[send][static_cast<std::size_t>(tap)].gain : 0.0f;
}

} // namespace pun::engine
