// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Modulation readouts (issue #119, ADR 0147; see mod_readout.hpp).

#include <pun/engine/mod_readout.hpp>

#include <pun/engine/effect.hpp>
#include <pun/engine/midi_fx.hpp>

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
    default: return mod_param_spec(address);
    }
}

float mod_display_value(const ModAddress& address, std::uint8_t kind, float unit) noexcept
{
    const ModParamSpec* spec = mod_target_spec(address, kind);
    return spec != nullptr ? mod_from_unit(*spec, unit) : std::numeric_limits<float>::quiet_NaN();
}

} // namespace pun::engine
