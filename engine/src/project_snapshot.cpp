// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/project_snapshot.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace pun::engine {

SamplerSound sound_of(const SamplerZone& zone, SoundSlot slot)
{
    if (slot == SoundSlot::b) {
        return zone.b;
    }
    SamplerSound s;
    s.sample = zone.sample;
    s.source = zone.source;
    s.shape = zone.shape;
    s.shape_readout = zone.shape_readout;
    s.root_key = zone.root_key;
    s.fine_tune_cents = zone.fine_tune_cents;
    s.loop = zone.loop;
    s.osc = zone.osc;
    s.slices = zone.slices; // issue #183
    s.keymap = zone.keymap; // issue #196
    s.speech = zone.speech; // issue #350
    s.speech_controls = zone.speech_controls;
    s.tempo_copies = zone.tempo_copies; // issue #339
    return s;
}

void set_sound(SamplerZone& zone, SoundSlot slot, const SamplerSound& sound)
{
    if (slot == SoundSlot::b) {
        zone.b = sound;
        return;
    }
    zone.sample = sound.sample;
    zone.source = sound.source;
    zone.shape = sound.shape;
    zone.shape_readout = sound.shape_readout;
    zone.root_key = sound.root_key;
    zone.fine_tune_cents = sound.fine_tune_cents;
    zone.loop = sound.loop;
    zone.osc = sound.osc;
    zone.slices = sound.slices; // issue #183
    zone.keymap = sound.keymap; // issue #196
    zone.speech = sound.speech; // issue #350
    zone.speech_controls = sound.speech_controls;
    zone.tempo_copies = sound.tempo_copies; // issue #339
}

BalanceGains balance_gains(float balance, bool has_a, bool has_b) noexcept
{
    if (!has_b) {
        return {1.0f, 0.0f};
    }
    if (!has_a) {
        return {0.0f, 1.0f};
    }
    const double x = std::isfinite(balance) ? std::clamp(static_cast<double>(balance), 0.0, 1.0) : 0.5;
    if (x == 0.0) {
        return {1.0f, 0.0f};
    }
    if (x == 1.0) {
        return {0.0f, 1.0f};
    }
    const double angle = x * std::numbers::pi / 2.0;
    return {static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle))};
}

} // namespace pun::engine
