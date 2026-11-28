// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/fm.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

namespace {

template <typename T>
T clamped(T v, T lo, T hi, T fallback) noexcept
{
    return std::isnan(v) ? fallback : std::clamp(v, lo, hi);
}

} // namespace

void clamp_fm(FmSettings& fm) noexcept
{
    const FmSettings d;
    fm.ratio = clamped(fm.ratio, FmSettings::min_ratio, FmSettings::max_ratio, d.ratio);
    fm.fine_cents = clamped(fm.fine_cents, -FmSettings::max_fine_cents, FmSettings::max_fine_cents, d.fine_cents);
    fm.amount = clamped(fm.amount, 0.0, FmSettings::max_amount, d.amount);
    fm.feedback = clamped(fm.feedback, 0.0, 1.0, d.feedback);
    AmpEnvelopeSettings& e = fm.envelope;
    const AmpEnvelopeSettings& de = d.envelope;
    e.attack_seconds = clamped(e.attack_seconds, 0.0, AmpEnvelopeSettings::max_seconds, de.attack_seconds);
    e.decay_seconds = clamped(e.decay_seconds, 0.0, AmpEnvelopeSettings::max_seconds, de.decay_seconds);
    e.sustain_level = clamped(e.sustain_level, 0.0f, 1.0f, de.sustain_level);
    e.release_seconds = clamped(e.release_seconds, 0.0, AmpEnvelopeSettings::max_seconds, de.release_seconds);
    fm.env_velocity = clamped(fm.env_velocity, 0.0f, 1.0f, d.env_velocity);
}

FmTargets fm_targets(const FmSettings& s, double sample_rate) noexcept
{
    FmSettings c = s;
    clamp_fm(c);
    FmTargets t;
    t.ratio = c.ratio * std::exp2(c.fine_cents / 1200.0);
    t.amount = c.amount;
    t.feedback = c.feedback * fm_max_feedback;
    t.envelope = AmpEnvelope::times(c.envelope, sample_rate > 0.0 ? sample_rate : 48000.0);
    t.env_velocity = c.env_velocity;
    return t;
}

} // namespace pun::engine
