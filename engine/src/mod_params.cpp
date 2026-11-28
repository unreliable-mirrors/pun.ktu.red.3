// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/mod_params.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace pun::engine {

float mod_to_unit(const ModParamSpec& spec, float value) noexcept
{
    if (value != value) {
        return 0.0f;
    }
    switch (spec.curve) {
    case ModCurve::linear:
    case ModCurve::db:
        if (value <= spec.min) {
            return 0.0f;
        }
        if (value >= spec.max) {
            return 1.0f;
        }
        return (value - spec.min) / (spec.max - spec.min);
    case ModCurve::log:
        if (value <= spec.min) {
            return 0.0f;
        }
        if (value >= spec.max) {
            return 1.0f;
        }
        return static_cast<float>(std::log(static_cast<double>(value) / spec.min) /
                                  std::log(static_cast<double>(spec.max) / spec.min));
    }
    return 0.0f;
}

float mod_from_unit(const ModParamSpec& spec, float unit) noexcept
{
    if (!(unit > 0.0f)) { // 0, below, NaN
        return spec.curve == ModCurve::db ? -std::numeric_limits<float>::infinity() : spec.min;
    }
    if (unit >= 1.0f) {
        return spec.max;
    }
    switch (spec.curve) {
    case ModCurve::linear:
    case ModCurve::db: return spec.min + unit * (spec.max - spec.min);
    case ModCurve::log:
        return static_cast<float>(spec.min * std::pow(static_cast<double>(spec.max) / spec.min, static_cast<double>(unit)));
    }
    return spec.min;
}

float mod_effective(const ModParamSpec& spec, float base, float sum) noexcept
{
    if (sum == 0.0f) {
        return base;
    }
    return mod_from_unit(spec, std::clamp(mod_to_unit(spec, base) + sum, 0.0f, 1.0f));
}

namespace {

// Issue #116: the compressors, the returns' processors and the limiter, by
// their own parameter index (track_compressor.hpp, return_delay.hpp,
// return_reverb.hpp, master_limiter.hpp).
constexpr ModParamSpec comp_specs[comp_mod_params] = {
    {-60.0f, 0.0f, ModCurve::linear}, // threshold, dB
    {1.0f, 20.0f, ModCurve::log},     // ratio
    {0.1f, 100.0f, ModCurve::log},    // attack, ms
    {5.0f, 2000.0f, ModCurve::log},   // release, ms
    {0.0f, 24.0f, ModCurve::linear},  // makeup, dB
    {0.0f, 24.0f, ModCurve::linear},  // knee, dB
};
constexpr ModParamSpec delay_free_ms_spec{1.0f, 2000.0f, ModCurve::log};
constexpr ModParamSpec delay_feedback_spec{0.0f, 0.95f, ModCurve::linear};
constexpr ModParamSpec delay_filter_spec{20.0f, 20000.0f, ModCurve::log};
constexpr ModParamSpec unit_spec{0.0f, 1.0f, ModCurve::linear}; // DELAY Mix, REVERB Size, Damp, Width
constexpr ModParamSpec reverb_decay_spec{0.2f, 20.0f, ModCurve::log};
constexpr ModParamSpec reverb_pre_spec{0.0f, 200.0f, ModCurve::linear};
constexpr ModParamSpec limit_ceiling_spec{-12.0f, 0.0f, ModCurve::linear};
constexpr ModParamSpec limit_release_spec{1.0f, 1000.0f, ModCurve::log};

} // namespace

const ModParamSpec* comp_mod_spec(std::size_t param) noexcept
{
    return param < comp_mod_params ? &comp_specs[param] : nullptr;
}

const ModParamSpec* delay_mod_spec(std::size_t param) noexcept
{
    switch (param) {
    case 3: return &delay_free_ms_spec; // DelayParam::free_ms
    case 4: return &delay_feedback_spec;
    case 5:                             // hp_hz
    case 6: return &delay_filter_spec;  // lp_hz
    case 7: return &unit_spec;          // mix
    default: return nullptr;            // time mode, division, feel, PING, Tail on Stop
    }
}

const ModParamSpec* reverb_mod_spec(std::size_t param) noexcept
{
    switch (param) {
    case 0: return &unit_spec;         // ReverbParam::size
    case 1: return &reverb_decay_spec; // decay
    case 2: return &reverb_pre_spec;   // pre_delay
    case 3:                            // damp
    case 4: return &unit_spec;         // width
    default: return nullptr;           // Freeze, Tail on Stop
    }
}

const ModParamSpec* limit_mod_spec(std::size_t param) noexcept
{
    switch (param) {
    case 0: return &limit_ceiling_spec; // LimitParam::ceiling
    case 1: return &limit_release_spec; // release
    default: return nullptr;            // lookahead: the latency
    }
}

const ModParamSpec& sound_param_spec(SoundParam param) noexcept
{
    switch (param) {
    case SoundParam::cutoff: return sound_cutoff_spec;
    case SoundParam::resonance: return sound_resonance_spec;
    case SoundParam::filter_env: return sound_filter_env_spec;
    case SoundParam::attack:
    case SoundParam::decay:
    case SoundParam::release:
    case SoundParam::filter_attack:
    case SoundParam::filter_decay:
    case SoundParam::filter_release:
    case SoundParam::fm_attack:
    case SoundParam::fm_decay:
    case SoundParam::fm_release: return sound_time_spec;
    case SoundParam::sustain:
    case SoundParam::filter_sustain:
    case SoundParam::fm_sustain: return sound_sustain_spec;
    case SoundParam::filter_vel:
    case SoundParam::fm_vel: return sound_filter_vel_spec;
    case SoundParam::fm_ratio: return sound_fm_ratio_spec;
    case SoundParam::fm_fine: return sound_fm_fine_spec;
    case SoundParam::fm_amount: return sound_fm_amount_spec;
    case SoundParam::fm_feedback: return sound_fm_feedback_spec;
    case SoundParam::balance: return sound_balance_spec;
    case SoundParam::b_offset: return sound_b_offset_spec;
    case SoundParam::a_oct:
    case SoundParam::b_oct: return sound_osc_oct_spec;
    case SoundParam::a_cents:
    case SoundParam::b_cents: return sound_osc_cents_spec;
    }
    return sound_sustain_spec;
}

ModDomainLayout mod_domain_layout(ModDomain domain) noexcept
{
    switch (domain) {
    case ModDomain::channel: return {true, 1, static_cast<std::uint8_t>(channel_param_count)};
    case ModDomain::sound: return {true, 2, static_cast<std::uint8_t>(sound_param_count)}; // A, B (issue #114)
    case ModDomain::midi_fx: // issue #115
        return {true, static_cast<std::uint8_t>(midi_fx_mod_slots), static_cast<std::uint8_t>(midi_fx_mod_params)};
    case ModDomain::track_fx: // issue #115: the 8 parameters and Mix
        return {true, static_cast<std::uint8_t>(track_fx_mod_slots), static_cast<std::uint8_t>(track_fx_mod_params)};
    case ModDomain::track_comp: return {true, 1, static_cast<std::uint8_t>(comp_mod_params)}; // issue #116
    case ModDomain::returns:
        return {false, static_cast<std::uint8_t>(return_mod_slots), static_cast<std::uint8_t>(return_mod_params)};
    case ModDomain::master:
        return {false, static_cast<std::uint8_t>(master_mod_slots), static_cast<std::uint8_t>(master_mod_params)};
    case ModDomain::modulator: // issue #117: by modulator, by setting
        return {false, static_cast<std::uint8_t>(modulator_mod_slots), static_cast<std::uint8_t>(modulator_mod_params)};
    }
    return {};
}

const ModParamSpec* mod_param_spec(const ModAddress& address) noexcept
{
    switch (address.domain) {
    case ModDomain::channel:
        if (address.slot != 0) {
            return nullptr;
        }
        switch (static_cast<ChannelParam>(address.param)) {
        case ChannelParam::level: return &channel_level_spec;
        case ChannelParam::pan: return &channel_pan_spec;
        case ChannelParam::send_a:
        case ChannelParam::send_b: return &send_amount_spec;
        }
        return nullptr;
    case ModDomain::sound:
        if (address.param >= sound_param_count) {
            return nullptr;
        }
        if (address.slot != sound_param_slot(static_cast<SoundParam>(address.param))) {
            return nullptr; // the zone's parameters at A, B offset at B
        }
        return &sound_param_spec(static_cast<SoundParam>(address.param));
    case ModDomain::track_fx:
        if (address.slot >= track_fx_mod_slots || address.param >= track_fx_mod_params) {
            return nullptr;
        }
        return address.param == track_fx_mix_param ? &fx_mix_spec : &fx_slot_param_spec; // the type's (effect_mod_spec)
    case ModDomain::midi_fx:
        if (address.slot >= midi_fx_mod_slots || address.param >= midi_fx_mod_params) {
            return nullptr;
        }
        return &fx_slot_param_spec; // the type's (midi_fx_mod_spec)
    case ModDomain::track_comp: return address.slot == 0 ? comp_mod_spec(address.param) : nullptr;
    case ModDomain::returns:
        if (address.slot >= return_mod_slots) {
            return nullptr;
        }
        if (address.param == return_level_param) {
            return &return_level_spec;
        }
        return address.slot == 0 ? delay_mod_spec(address.param) : reverb_mod_spec(address.param);
    case ModDomain::master:
        switch (address.slot) {
        case master_comp_slot: return comp_mod_spec(address.param);
        case master_limit_slot: return limit_mod_spec(address.param);
        case master_level_slot: return address.param == 0 ? &master_level_spec : nullptr;
        default: return nullptr;
        }
    case ModDomain::modulator:
        if (address.slot >= modulator_mod_slots || address.param >= modulator_mod_params) {
            return nullptr;
        }
        return &modulator_setting_slot_spec; // the target modulator type's (modulator_setting_mod_spec)
    }
    return nullptr;
}

ModParamIndex::ModParamIndex(std::size_t track_count) noexcept : track_count_(track_count)
{
    std::size_t at = 0;
    for (std::size_t d = 0; d < mod_domain_count; ++d) {
        offset_[d] = at;
        const ModDomainLayout l = mod_domain_layout(static_cast<ModDomain>(d));
        at += (l.per_track ? track_count : 1) * static_cast<std::size_t>(l.slots) * l.params;
    }
    size_ = at;
}

std::size_t ModParamIndex::index(const ModAddress& address) const noexcept
{
    const auto d = static_cast<std::size_t>(address.domain);
    if (d >= mod_domain_count) {
        return npos;
    }
    const ModDomainLayout l = mod_domain_layout(address.domain);
    if (address.slot >= l.slots || address.param >= l.params) {
        return npos;
    }
    if (l.per_track ? address.track >= track_count_ : address.track != 0) {
        return npos;
    }
    if (mod_param_spec(address) == nullptr) {
        return npos;
    }
    const std::size_t track = l.per_track ? address.track : 0;
    return offset_[d] + (track * l.slots + address.slot) * l.params + address.param;
}

} // namespace pun::engine
