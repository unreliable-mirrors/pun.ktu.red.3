// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Modulation readouts (issue #119, ADR 0147; see mod_readout.hpp).

#include <pun/engine/mod_readout.hpp>

#include <pun/engine/effect.hpp>
#include <pun/engine/midi_fx.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace pun::engine {

ModReadoutBuffer::ModReadoutBuffer() : buffers_(std::make_unique<std::array<ModReadout, 3>>()) {}

void ModReadoutBuffer::publish() noexcept
{
    // Release: the snapshot's contents before the swap; acquire: the buffer
    // handed back is no longer the reader's.
    const std::uint8_t previous = middle_.exchange(static_cast<std::uint8_t>(back_ | fresh), std::memory_order_acq_rel);
    back_ = static_cast<std::uint8_t>(previous & 3u);
}

const ModReadout& ModReadoutBuffer::read() noexcept
{
    if ((middle_.load(std::memory_order_relaxed) & fresh) != 0) {
        const std::uint8_t previous = middle_.exchange(front_, std::memory_order_acq_rel);
        front_ = static_cast<std::uint8_t>(previous & 3u);
    }
    return (*buffers_)[front_];
}

namespace {

// ADR 0381: old_master_level_spec by its top, in tenths of a dB.
constexpr std::size_t old_master_tops = 61; // 0..+6 dB
static_assert(master_level_max_db == 6.0f);
constexpr auto old_master_specs = [] {
    std::array<ModParamSpec, old_master_tops> specs{};
    for (std::size_t i = 0; i < specs.size(); ++i) {
        specs[i] = old_master_level_spec(static_cast<float>(i) / 10.0f);
    }
    return specs;
}();

} // namespace

std::uint8_t master_level_mod_kind(bool old_range, float level_db) noexcept
{
    if (!old_range) {
        return 0;
    }
    const float top = old_master_level_spec(level_db).max;
    return static_cast<std::uint8_t>(1 + std::lround(top * 10.0f));
}

const ModParamSpec* mod_target_spec(const ModAddress& address, std::uint8_t kind) noexcept
{
    switch (address.domain) {
    case ModDomain::track_fx:
        if (address.slot >= track_fx_mod_slots || address.param >= track_fx_mod_params) {
            return nullptr;
        }
        if (static_cast<EffectType>(kind) == EffectType::none) {
            return nullptr; // an empty slot
        }
        return address.param == track_fx_mix_param ? &fx_mix_spec
                                                   : effect_mod_spec(static_cast<EffectType>(kind), address.param);
    case ModDomain::midi_fx:
        if (address.slot >= midi_fx_mod_slots || address.param >= midi_fx_mod_params) {
            return nullptr;
        }
        return midi_fx_mod_spec(static_cast<MidiFxType>(kind), address.param);
    case ModDomain::modulator:
        if (address.slot >= modulator_count) {
            return nullptr;
        }
        return modulator_setting_mod_spec(static_cast<ModType>(kind), address.param);
    case ModDomain::master:
        if (address.slot == master_level_slot && address.param == 0 && kind > 0) {
            return &old_master_specs[std::min<std::size_t>(kind, old_master_tops) - 1];
        }
        return mod_param_spec(address);
    case ModDomain::sound: // issue #440: Cutoff in KEY, the offset in semitones
        if (address.param == static_cast<std::uint8_t>(SoundParam::cutoff) && kind == sound_cutoff_key_kind &&
            mod_param_spec(address) != nullptr) {
            return &sound_cutoff_key_spec;
        }
        return mod_param_spec(address);
    default: return mod_param_spec(address);
    }
}

float mod_display_value(const ModAddress& address, std::uint8_t kind, float unit) noexcept
{
    const ModParamSpec* spec = mod_target_spec(address, kind);
    return spec != nullptr ? mod_from_unit(*spec, unit) : std::numeric_limits<float>::quiet_NaN();
}

} // namespace pun::engine
