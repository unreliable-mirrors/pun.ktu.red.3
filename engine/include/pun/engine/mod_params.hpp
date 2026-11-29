// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The registry of modulatable parameters (issue #108, ADR 0135, 0136).
//
// Every parameter a modulator can reach has an address (the domain, the
// track, the slot, the parameter) and a spec: its range and the curve that
// maps its units to and from the control's normalised 0..1 (what a tile's
// fill and a learned CC use, ADR 0112). The modulation matrix (mod_matrix.hpp)
// sums in 0..1: effective = clamp(base + sum of FROM + v x (TO - FROM), 0, 1), mapped
// back to units by the parameter's spec.
//
// Curves:
// - linear: value = min + u (max - min);
// - log:    value = min (max / min)^u (min > 0: frequencies, times);
// - db:     linear in dB from min to max, and u = 0 is -inf (min is the
//           knob's bottom, heard as off: Level and the sends, -60..+6).
//
// Domains (ADR 0135). The channel (#108), the sound (#114, ADR 0142), TRACK
// FX and MIDI FX (#115, ADR 0143), the track compressor, the returns and the
// master (#116, ADR 0144) and the modulators' own settings (#117, ADR 0145)
// are built. A domain whose layout has 0 parameters is not modulatable.
// Discrete choices, switches and buttons are never modulatable (ADR 0064).
//
// ModParamIndex gives every address of an engine (its track count) a dense
// index, so the matrix and the processors find a parameter's modulation
// with an array lookup.

#include <cstddef>
#include <cstdint>

namespace pun::engine {

enum class ModDomain : std::uint8_t {
    sound,      // A / B by slot (#114)
    midi_fx,    // by slot (#115)
    track_fx,   // by slot, with its Mix (#115)
    channel,    // level, pan, sends (#108)
    track_comp, // the track compressor (#116)
    returns,    // the returns' DELAY (slot 0) and REVERB (slot 1) (#116)
    master,     // COMP, LIMIT, level (#116)
    modulator,  // the modulators' own settings, by modulator (#117)
};
inline constexpr std::size_t mod_domain_count = 8;

enum class ModCurve : std::uint8_t { linear, log, db };

// The sound domain (issue #114): per track; slot 0 is sound A, which holds
// the zone-wide parameters (one filter, one amp envelope and one A/B balance
// per note), and slot 1 is sound B, which holds its note offset. Every other
// pair (A + b_offset, B + the rest) is not modulatable.
// ADR 0174 adds the filter envelope (Attack, Decay, Sustain, Release and VEL)
// at the end, in slot A.
enum class SoundParam : std::uint8_t {
    cutoff,
    resonance,
    filter_env,
    attack,
    decay,
    sustain,
    release,
    balance,
    b_offset,
    filter_attack,
    filter_decay,
    filter_sustain,
    filter_release,
    filter_vel,
    // ADR 0191 (issue #168): an oscillator sound's OCT and fine tune, A's
    // in slot A, B's in slot B.
    a_oct,
    a_cents,
    b_oct,
    b_cents,
    // ADR 0192 (issue #170): the FM operator (RATIO, FINE, AMOUNT, FEEDBACK)
    // and its envelope (A, D, S, R and VEL), in slot A.
    fm_ratio,
    fm_fine,
    fm_amount,
    fm_feedback,
    fm_attack,
    fm_decay,
    fm_sustain,
    fm_release,
    fm_vel,
};
inline constexpr std::size_t sound_param_count = 27;
inline constexpr std::uint8_t sound_slot_a = 0;
inline constexpr std::uint8_t sound_slot_b = 1;
// The slot a sound parameter lives in.
[[nodiscard]] constexpr std::uint8_t sound_param_slot(SoundParam param) noexcept
{
    return param == SoundParam::b_offset || param == SoundParam::b_oct || param == SoundParam::b_cents ? sound_slot_b
                                                                                                       : sound_slot_a;
}

// The channel domain: per track, slot 0.
enum class ChannelParam : std::uint8_t { level, pan, send_a, send_b };
inline constexpr std::size_t channel_param_count = 4;

// TRACK FX and MIDI FX (issue #115, ADR 0143): per track, by slot (8 and 4,
// as fx_chain.hpp / midi_fx.hpp), by the slot's parameter index. What an
// index means, and whether it is modulatable, is the type's in the slot
// (effect_mod_spec in effect.hpp, midi_fx_mod_spec in midi_fx.hpp): the
// address stays when the type changes, and reaches the new type's parameter
// of that index if it is continuous; otherwise it is ignored. TRACK FX: the
// effect's 8 parameters (0..7) and the slot's Mix (8). MIDI FX: the 9
// parameters (0..8).
inline constexpr std::size_t track_fx_mod_slots = 8; // ADR 0245 (issue #216): 8 TRACK FX slots
inline constexpr std::size_t track_fx_mod_params = 9;
inline constexpr std::uint8_t track_fx_mix_param = 8;
inline constexpr std::size_t midi_fx_mod_slots = 4;
inline constexpr std::size_t midi_fx_mod_params = 9;

// The track compressor (issue #116, ADR 0144): per track, slot 0, by
// CompParam (track_compressor.hpp: threshold, ratio, attack, release,
// makeup, knee); all six are continuous. ON and AUTO are switches.
inline constexpr std::size_t comp_mod_params = 6;

// The returns (issue #116): global; slot 0 is return A (its DELAY), slot 1
// return B (its REVERB). The parameter is the processor's own index
// (DelayParam / ReverbParam), and return_level_param is the return's Level.
// Continuous: DELAY free_ms, feedback, hp_hz, lp_hz, mix; REVERB size,
// decay, pre_delay, damp, width; both Levels. The rest (time mode,
// division, feel, PING, Freeze, Tail on Stop) are choices and switches.
inline constexpr std::size_t return_mod_slots = 2;
inline constexpr std::size_t return_mod_params = 11;
inline constexpr std::uint8_t return_level_param = 10;

// The master (issue #116): global; slot 0 is the master COMP (by CompParam),
// slot 1 the LIMIT (by LimitParam: ceiling and release; lookahead is not a
// target, it sets the latency), slot 2 the master Level (param 0).
inline constexpr std::size_t master_mod_slots = 3;
inline constexpr std::size_t master_mod_params = 6;
inline constexpr std::uint8_t master_comp_slot = 0;
inline constexpr std::uint8_t master_limit_slot = 1;
inline constexpr std::uint8_t master_level_slot = 2;

// The modulators' own settings (issue #117, ADR 0145): global; the slot is
// the modulator (0..15, M1..M16), the parameter its setting's index (0..19,
// ModulatorSettings::values). What an index means, and whether it is
// modulatable, is the type's of the target modulator
// (modulator_setting_mod_spec in mod_matrix.hpp): the address stays when
// the type changes, and reaches the new type's setting of that index if it
// is continuous; otherwise it is ignored (as TRACK FX, ADR 0143). A
// modulator can't target its own settings (the bank refuses it).
inline constexpr std::size_t modulator_mod_slots = 16;  // modulator_count
inline constexpr std::size_t modulator_mod_params = 20; // mod_setting_count

struct ModAddress {
    ModDomain domain = ModDomain::channel;
    std::uint8_t track = 0; // per-track domains; 0 otherwise
    std::uint8_t slot = 0;  // sound A / B, an FX slot, a return, a modulator; 0 where there is one
    std::uint8_t param = 0; // the domain's parameter (ChannelParam, ...)

    friend constexpr bool operator==(const ModAddress&, const ModAddress&) = default;
};

[[nodiscard]] constexpr ModAddress channel_address(std::size_t track, ChannelParam param) noexcept
{
    return {ModDomain::channel, static_cast<std::uint8_t>(track), 0, static_cast<std::uint8_t>(param)};
}

// A sound parameter of a track, in its slot.
[[nodiscard]] constexpr ModAddress sound_address(std::size_t track, SoundParam param) noexcept
{
    return {ModDomain::sound, static_cast<std::uint8_t>(track), sound_param_slot(param), static_cast<std::uint8_t>(param)};
}

// A TRACK FX parameter (0..7) or the Mix (track_fx_mix_param) of a slot.
[[nodiscard]] constexpr ModAddress track_fx_address(std::size_t track, std::size_t slot, std::size_t param) noexcept
{
    return {ModDomain::track_fx, static_cast<std::uint8_t>(track), static_cast<std::uint8_t>(slot),
            static_cast<std::uint8_t>(param)};
}

// A MIDI FX parameter of a slot.
[[nodiscard]] constexpr ModAddress midi_fx_address(std::size_t track, std::size_t slot, std::size_t param) noexcept
{
    return {ModDomain::midi_fx, static_cast<std::uint8_t>(track), static_cast<std::uint8_t>(slot),
            static_cast<std::uint8_t>(param)};
}

// A track compressor parameter (by CompParam's index).
[[nodiscard]] constexpr ModAddress track_comp_address(std::size_t track, std::size_t param) noexcept
{
    return {ModDomain::track_comp, static_cast<std::uint8_t>(track), 0, static_cast<std::uint8_t>(param)};
}

// A return's processor parameter (DelayParam for return 0, ReverbParam for
// return 1), or its Level (return_level_param).
[[nodiscard]] constexpr ModAddress return_address(std::size_t ret, std::size_t param) noexcept
{
    return {ModDomain::returns, 0, static_cast<std::uint8_t>(ret), static_cast<std::uint8_t>(param)};
}

// A master parameter: the COMP (CompParam), the LIMIT (LimitParam), or the
// Level (master_level_slot, param 0).
[[nodiscard]] constexpr ModAddress master_address(std::size_t slot, std::size_t param) noexcept
{
    return {ModDomain::master, 0, static_cast<std::uint8_t>(slot), static_cast<std::uint8_t>(param)};
}

// A setting (0..19) of modulator `m` (0..15).
[[nodiscard]] constexpr ModAddress modulator_setting_address(std::size_t m, std::size_t setting) noexcept
{
    return {ModDomain::modulator, 0, static_cast<std::uint8_t>(m), static_cast<std::uint8_t>(setting)};
}

struct ModParamSpec {
    float min = 0.0f;
    float max = 1.0f;
    ModCurve curve = ModCurve::linear;
};

// The track and master compressors (issue #116), the tiles' ranges and
// curves (track_fx.cpp end_ctl_value_spec): Thresh -60..0 dB, Ratio 1..20
// (log), Attack 0.1..100 ms (log), Release 5..2000 ms (log), Makeup
// 0..24 dB, Knee 0..24 dB. By CompParam's index; nullptr past it.
[[nodiscard]] const ModParamSpec* comp_mod_spec(std::size_t param) noexcept;
// The DELAY (by DelayParam) and the REVERB (by ReverbParam), as the MASTER
// tab's tiles (master_tab.cpp): DELAY FREE time 1..2000 ms (log), Fdbk
// 0..0.95, HP / LP 20..20000 Hz (log), Mix 0..1; REVERB Size 0..1, Decay
// 0.2..20 s (log), Pre 0..200 ms, Damp 0..1, Width 0..1. nullptr for a
// choice or a switch.
[[nodiscard]] const ModParamSpec* delay_mod_spec(std::size_t param) noexcept;
[[nodiscard]] const ModParamSpec* reverb_mod_spec(std::size_t param) noexcept;
// The LIMIT (by LimitParam): Ceiling -12..0 dB, Release 1..1000 ms (log);
// nullptr for Lookahead.
[[nodiscard]] const ModParamSpec* limit_mod_spec(std::size_t param) noexcept;
// A return's Level: the Return fader, -60 (-inf)..+6 dB, as a track's.
inline constexpr ModParamSpec return_level_spec{-60.0f, 6.0f, ModCurve::db};
// The master Level: the master fader, -60 (-inf)..0 dB (cut only).
inline constexpr ModParamSpec master_level_spec{-60.0f, 0.0f, ModCurve::db};

// TRACK FX and MIDI FX addresses (issue #115): the registry's spec is this
// placeholder (0..1, linear), as the range and curve belong to the type in
// the slot (effect_mod_spec, midi_fx_mod_spec).
inline constexpr ModParamSpec fx_slot_param_spec{0.0f, 1.0f, ModCurve::linear};
// The TRACK FX Mix: 0..1, linear (the tile's 0-100%).
inline constexpr ModParamSpec fx_mix_spec{0.0f, 1.0f, ModCurve::linear};
// Modulator settings (issue #117): the registry's placeholder (0..1,
// linear); the range and curve are the target modulator's type's
// (modulator_setting_mod_spec).
inline constexpr ModParamSpec modulator_setting_slot_spec{0.0f, 1.0f, ModCurve::linear};

// The channel's specs: the same scales as the TRACK FX knobs (ui::knob_db:
// the bottom, -60, is -inf).
inline constexpr ModParamSpec channel_level_spec{-60.0f, 6.0f, ModCurve::db};
inline constexpr ModParamSpec channel_pan_spec{-1.0f, 1.0f, ModCurve::linear};
inline constexpr ModParamSpec send_amount_spec{-60.0f, 6.0f, ModCurve::db};

// The sound's specs (issue #114): the SHAPE controls' ranges (ADR 0112). The
// filter envelope's A / D / S / R take the amp envelope's (ADR 0174).
// Cutoff and the A / D / R times are log (a time of 0 is below the range:
// it maps to 0, and any modulation lifts it to at least 1 ms); the rest
// linear. B offset is rounded to whole semitones where it is read.
inline constexpr ModParamSpec sound_cutoff_spec{20.0f, 20000.0f, ModCurve::log};
inline constexpr ModParamSpec sound_resonance_spec{0.0f, 1.0f, ModCurve::linear};
inline constexpr ModParamSpec sound_filter_env_spec{-10.0f, 10.0f, ModCurve::linear};
inline constexpr ModParamSpec sound_time_spec{0.001f, 30.0f, ModCurve::log}; // attack, decay, release (s)
inline constexpr ModParamSpec sound_sustain_spec{0.0f, 1.0f, ModCurve::linear};
inline constexpr ModParamSpec sound_balance_spec{0.0f, 1.0f, ModCurve::linear};
inline constexpr ModParamSpec sound_b_offset_spec{-24.0f, 24.0f, ModCurve::linear};
inline constexpr ModParamSpec sound_filter_vel_spec{0.0f, 1.0f, ModCurve::linear}; // ADR 0174
// An oscillator's OCT (rounded to whole octaves where it is read) and fine
// tune in cents (ADR 0191).
inline constexpr ModParamSpec sound_osc_oct_spec{-3.0f, 3.0f, ModCurve::linear};
inline constexpr ModParamSpec sound_osc_cents_spec{-100.0f, 100.0f, ModCurve::linear};
// FM (ADR 0192): RATIO 0.5..16 (log: equal steps are equal intervals), FINE
// -50..+50 cents, AMOUNT 0..10, FEEDBACK 0..1; its envelope takes the amp
// envelope's specs, VEL the filter's.
inline constexpr ModParamSpec sound_fm_ratio_spec{0.5f, 16.0f, ModCurve::log};
inline constexpr ModParamSpec sound_fm_fine_spec{-50.0f, 50.0f, ModCurve::linear};
inline constexpr ModParamSpec sound_fm_amount_spec{0.0f, 10.0f, ModCurve::linear};
inline constexpr ModParamSpec sound_fm_feedback_spec{0.0f, 1.0f, ModCurve::linear};
// A sound parameter's spec.
[[nodiscard]] const ModParamSpec& sound_param_spec(SoundParam param) noexcept;

// Units to 0..1 (clamped; NaN: 0) and back (u clamped to 0..1). The ends
// map exactly: to_unit(min) = 0, from_unit(1) = max; for db, anything at or
// below min (-inf too) is 0, and from_unit(0) is -inf.
[[nodiscard]] float mod_to_unit(const ModParamSpec& spec, float value) noexcept;
[[nodiscard]] float mod_from_unit(const ModParamSpec& spec, float unit) noexcept;
// A parameter's effective value under a sum (0..1 space): the base as it is
// when the sum is exactly 0 (bit-identical), else mod_from_unit(spec,
// clamp(mod_to_unit(spec, base) + sum, 0, 1)).
[[nodiscard]] float mod_effective(const ModParamSpec& spec, float base, float sum) noexcept;

// How a domain is laid out: per track or global, how many slots, how many
// parameters per slot. params == 0: not modulatable (yet).
struct ModDomainLayout {
    bool per_track = false;
    std::uint8_t slots = 0;
    std::uint8_t params = 0;
};
[[nodiscard]] ModDomainLayout mod_domain_layout(ModDomain domain) noexcept;

// The spec of a parameter, or nullptr when the address is not a
// modulatable parameter (track not checked: ModParamIndex does).
[[nodiscard]] const ModParamSpec* mod_param_spec(const ModAddress& address) noexcept;

// Dense indices for an engine's addresses: [0, size()).
class ModParamIndex {
public:
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    explicit ModParamIndex(std::size_t track_count = 0) noexcept;

    [[nodiscard]] std::size_t track_count() const noexcept { return track_count_; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    // npos for an address out of range or not modulatable.
    [[nodiscard]] std::size_t index(const ModAddress& address) const noexcept;
    [[nodiscard]] bool valid(const ModAddress& address) const noexcept { return index(address) != npos; }
    // The sound domain directly (track < track_count), in the param's slot.
    [[nodiscard]] std::size_t sound(std::size_t track, SoundParam param) const noexcept
    {
        return offset_[static_cast<std::size_t>(ModDomain::sound)] +
               (track * 2 + sound_param_slot(param)) * sound_param_count + static_cast<std::size_t>(param);
    }
    // TRACK FX / MIDI FX directly (track < track_count, slot < 8 / 4, param < 9).
    [[nodiscard]] std::size_t track_fx(std::size_t track, std::size_t slot, std::size_t param) const noexcept
    {
        return offset_[static_cast<std::size_t>(ModDomain::track_fx)] +
               (track * track_fx_mod_slots + slot) * track_fx_mod_params + param;
    }
    [[nodiscard]] std::size_t midi_fx(std::size_t track, std::size_t slot, std::size_t param) const noexcept
    {
        return offset_[static_cast<std::size_t>(ModDomain::midi_fx)] +
               (track * midi_fx_mod_slots + slot) * midi_fx_mod_params + param;
    }
    // The track compressor, the returns and the master directly (issue #116).
    [[nodiscard]] std::size_t track_comp(std::size_t track, std::size_t param) const noexcept
    {
        return offset_[static_cast<std::size_t>(ModDomain::track_comp)] + track * comp_mod_params + param;
    }
    [[nodiscard]] std::size_t returns(std::size_t ret, std::size_t param) const noexcept
    {
        return offset_[static_cast<std::size_t>(ModDomain::returns)] + ret * return_mod_params + param;
    }
    [[nodiscard]] std::size_t master(std::size_t slot, std::size_t param) const noexcept
    {
        return offset_[static_cast<std::size_t>(ModDomain::master)] + slot * master_mod_params + param;
    }
    // A modulator's setting directly (issue #117: m < 16, setting < 20).
    [[nodiscard]] std::size_t modulator(std::size_t m, std::size_t setting) const noexcept
    {
        return offset_[static_cast<std::size_t>(ModDomain::modulator)] + m * modulator_mod_params + setting;
    }
    // The channel domain directly (track < track_count).
    [[nodiscard]] std::size_t channel(std::size_t track, ChannelParam param) const noexcept
    {
        return offset_[static_cast<std::size_t>(ModDomain::channel)] + track * channel_param_count +
               static_cast<std::size_t>(param);
    }

private:
    std::size_t track_count_ = 0;
    std::size_t size_ = 0;
    std::size_t offset_[mod_domain_count]{};
};

} // namespace pun::engine
