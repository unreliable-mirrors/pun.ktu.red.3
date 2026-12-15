// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/track_fx.hpp>

#include <pun/engine/comp_effect.hpp>
#include <pun/engine/delay_effect.hpp>
#include <pun/engine/gate_effect.hpp>
#include <pun/ui/rate_source.hpp>
#include <pun/ui/tracks_row.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <complex>
#include <limits>
#include <cstdio>
#include <numbers>

namespace pun::ui {

namespace {

using engine::AutopanEffect;
using engine::BitcrusherEffect;
using engine::ChopEffect;
using engine::CompEffect;
using engine::CompParam;
using engine::DelayEffect;
using engine::DistortionEffect;
using engine::ReverbEffect;
using engine::EqEffect;
using engine::EffectType;
using engine::FilterEffect;
using engine::GateEffect;
using engine::FxSlotStatus;
using engine::TremoloEffect;
using K = TfxCtlKind;

constexpr std::string_view dot = " \xc2\xb7 "; // " · "
constexpr std::string_view prefix = "trackfx_";

float param(const FxSlotStatus& s, std::size_t i) noexcept
{
    const float v = s.params.values[i];
    return v == v ? v : 0.0f;
}

int iparam(const FxSlotStatus& s, std::size_t i, int lo, int hi) noexcept
{
    return std::clamp(static_cast<int>(std::lround(param(s, i))), lo, hi);
}

std::string fixed(double v, int decimals)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.*f", decimals, v);
    return buf;
}

std::string signed_fixed(double v, int decimals)
{
    const auto s = fixed(v, decimals);
    return v >= 0.0 && s.front() != '-' ? "+" + s : s;
}

std::string percent(float v)
{
    return std::to_string(static_cast<int>(std::lround(v * 100.0f))) + "%";
}

// Hz as "750HZ", "9.6K", "12.0K".
std::string hz_text(double hz)
{
    if (hz < 1000.0) {
        return std::to_string(static_cast<int>(std::lround(hz))) + "HZ";
    }
    return fixed(hz / 1000.0, hz < 10000.0 ? 2 : 1) + "K";
}

constexpr std::array<std::string_view, 5> shape_names{"SINE", "TRI", "SQUARE", "SAW UP", "SAW DN"};
constexpr std::array<std::string_view, 3> type_names{"SOFT", "HARD", "FOLD"};
constexpr std::array<std::string_view, 4> mode_names{"LP", "HP", "BP", "NOTCH"};

constexpr std::array<TfxCtlSpec, 7> tremolo_ctls{{
    {"rate", "Rate", K::tile, false},
    {"depth", "Depth", K::tile, false},
    {"shape", "Shape", K::choice, false},
    {"phase", "Phase", K::tile, false},
    {"mix", "Mix", K::tile, false},
    {"ratemode", "Rate Mode", K::choice, true, "Mode", false, false, true}, // issue #307: at 220 too
    {"launch", "On Scene Launch", K::choice, true, "Launch"},
}};
constexpr std::array<TfxCtlSpec, 6> distortion_ctls{{
    {"drive", "Drive", K::tile, false},
    {"tone", "Tone", K::tile, false},
    {"type", "Type", K::choice, false},
    {"mix", "Mix", K::tile, false},
    {"out", "Out", K::tile, false},
    {"autogain", "Auto Gain", K::choice, true, "Auto"},
}};
constexpr std::array<TfxCtlSpec, 4> bitcrusher_ctls{{
    {"bits", "Bits", K::tile, false},
    {"down", "Rate", K::tile, false},
    {"mix", "Mix", K::tile, false},
    {"dither", "Dither", K::choice, true},
}};
constexpr std::array<TfxCtlSpec, 5> filter_ctls{{
    {"mode", "Mode", K::choice, false},
    {"cutoff", "Cutoff", K::tile, false},
    {"reso", "Reso", K::tile, false},
    {"mix", "Mix", K::tile, false},
    {"slope", "Slope", K::choice, true},
}};
// LO-FI (issue #193): AGE big and first; every part 0..100% of its 0..1.
// Keys are unique across the types, so its DRIVE is "tapedrive".
constexpr std::array<TfxCtlSpec, 9> lofi_ctls{{
    {"age", "Age", K::tile, false, {}, true},
    {"wow", "Wow", K::tile, false},
    {"flutter", "Flutter", K::tile, false, "Flut"},
    {"tapedrive", "Drive", K::tile, false},
    {"hiss", "Hiss", K::tile, false},
    {"crackle", "Crackle", K::tile, false, "Crack"},
    {"lowpass", "Low-Pass", K::tile, false, "LP"},
    {"highpass", "High-Pass", K::tile, false, "HP"},
    {"mix", "Mix", K::tile, false},
}};
// DELAY (issue #220, ADR 0248 / 0252): one 3 x 2 at every width, RATE FDBK
// PING / HP LP MIX; Rate Mode and Tail on Stop at 400. Rate is the stepped
// list of the 15 synced rates (TREMOLO's, slowest first), or ms in FREE.
// "rate", "ratemode" and "mix" are TREMOLO's keys (learn is by slot);
// "tail" is REVERB's too.
constexpr std::array<TfxCtlSpec, 8> delay_ctls{{
    {"rate", "Rate", K::tile, false},
    {"feedback", "Fdbk", K::tile, false},
    {"ping", "Ping", K::choice, false},
    {"hp", "HP", K::tile, false},
    {"lp", "LP", K::tile, false},
    {"mix", "Mix", K::tile, false},
    {"ratemode", "Rate Mode", K::choice, true, "Mode"},
    {"tail", "Tail on Stop", K::choice, true, "Tail", false, true},
}};
// REVERB (issue #220, ADR 0248 / 0253): SIZE DECAY FREEZE / PRE DAMP MIX;
// Width and Tail on Stop at 400. FREEZE is first-level (played live), lit
// while frozen.
constexpr std::array<TfxCtlSpec, 8> reverb_ctls{{
    {"size", "Size", K::tile, false},
    {"decay", "Decay", K::tile, false},
    {"freeze", "Freeze", K::choice, false, "Frz", false, true},
    {"pre", "Pre", K::tile, false},
    {"damp", "Damp", K::tile, false},
    {"mix", "Mix", K::tile, false},
    {"width", "Width", K::tile, true},
    {"tail", "Tail on Stop", K::choice, true, "Tail", false, true},
}};

bool is_delay(const FxSlotStatus& s) noexcept
{
    return s.type == EffectType::delay;
}

bool is_reverb(const FxSlotStatus& s) noexcept
{
    return s.type == EffectType::reverb;
}

bool delay_free(const FxSlotStatus& s) noexcept
{
    return param(s, DelayEffect::time_mode) >= 0.5f;
}

// A parameter, or its default where the status holds none (NaN).
float param_or(const FxSlotStatus& s, std::size_t i, float def) noexcept
{
    const float v = s.params.values[i];
    return v == v ? v : def;
}

float delay_feedback(const FxSlotStatus& s) noexcept
{
    return std::clamp(param_or(s, DelayEffect::feedback, DelayEffect::default_feedback), 0.0f, DelayEffect::max_feedback);
}

float delay_hz(const FxSlotStatus& s, std::size_t i) noexcept
{
    return std::clamp(param_or(s, i, i == DelayEffect::hp_hz ? DelayEffect::default_hp_hz : DelayEffect::default_lp_hz),
                      DelayEffect::min_hz, DelayEffect::max_hz);
}

float delay_free_ms(const FxSlotStatus& s) noexcept
{
    return std::clamp(param_or(s, DelayEffect::free_ms, DelayEffect::default_ms), DelayEffect::min_ms, DelayEffect::max_ms);
}

int delay_rate_of(const FxSlotStatus& s) noexcept
{
    return std::clamp(static_cast<int>(std::lround(param_or(s, DelayEffect::rate, DelayEffect::default_rate))), 0,
                      DelayEffect::rate_count - 1);
}

// HP at its bottom and LP at its top are OFF (ADR 0252: 20 Hz / 20 kHz).
bool delay_filter_off(bool hp, float hz) noexcept
{
    return hp ? hz <= DelayEffect::min_hz * 1.001f : hz >= DelayEffect::max_hz * 0.999f;
}

// REVERB's settings, clamped as ReverbNetwork's setter does (0091).
constexpr float reverb_min_decay = 0.2f;
constexpr float reverb_max_decay = 20.0f;
constexpr float reverb_max_pre = 200.0f;

float reverb_unit(const FxSlotStatus& s, std::size_t i, float def) noexcept
{
    return std::clamp(param_or(s, i, def), 0.0f, 1.0f);
}

float reverb_decay(const FxSlotStatus& s) noexcept
{
    return std::clamp(param_or(s, ReverbEffect::decay, 2.0f), reverb_min_decay, reverb_max_decay);
}

float reverb_pre(const FxSlotStatus& s) noexcept
{
    return std::clamp(param_or(s, ReverbEffect::pre_delay, 10.0f), 0.0f, reverb_max_pre);
}

bool switch_on(const FxSlotStatus& s, std::size_t i, bool def) noexcept
{
    return param_or(s, i, def ? 1.0f : 0.0f) >= 0.5f;
}

// "2.0" under 10 s, "12" from 10 (the tile adds "S", the head " S").
std::string decay_text(float seconds)
{
    return seconds < 9.95f ? fixed(seconds, 1) : std::to_string(static_cast<int>(std::lround(seconds)));
}

// AUTOPAN (issue #215, ADR 0244): TREMOLO's tiles (tremolo_ctls) over the
// same parameter indices: Rate (stepped over its 24 synced rates, or FREE
// Hz), Depth, Shape (with RANDOM), Phase (0..360 degrees), Mix; Rate Mode
// and On Scene Launch at 400. The keys are TREMOLO's, so a control learned
// on a slot's Rate turns whichever of the two is in it.
static_assert(AutopanEffect::rate_mode == TremoloEffect::rate_mode && AutopanEffect::division == TremoloEffect::division &&
              AutopanEffect::feel == TremoloEffect::feel && AutopanEffect::free_hz == TremoloEffect::free_hz &&
              AutopanEffect::depth == TremoloEffect::depth && AutopanEffect::shape == TremoloEffect::shape &&
              AutopanEffect::phase == TremoloEffect::stereo_phase &&
              AutopanEffect::on_scene_launch == TremoloEffect::on_scene_launch);
constexpr std::array<std::string_view, 6> pan_shape_names{"SINE", "TRI", "SQUARE", "SAW UP", "SAW DN", "RANDOM"};
static_assert(AutopanEffect::shape_count == static_cast<int>(pan_shape_names.size()));

// EQ (issue #228, ADR 0255): by band, the gains over their frequencies (3 x
// 2, track_fx_grid_columns); Low Cut, Mid Q and Mix at 400. Keys are unique
// across the types (LO-FI has lowpass / highpass).
constexpr std::array<TfxCtlSpec, 9> eq_ctls{{
    {"lowgain", "Low", K::tile, false},
    {"midgain", "Mid", K::tile, false},
    {"highgain", "High", K::tile, false},
    {"lowfreq", "Low F", K::tile, false, "Lo F"},
    {"midfreq", "Mid F", K::tile, false},
    {"highfreq", "High F", K::tile, false, "Hi F"},
    {"lowcut", "Low Cut", K::tile, true, "Cut"},
    {"midq", "Mid Q", K::tile, true},
    {"mix", "Mix", K::tile, true},
}};
constexpr std::array<std::pair<std::string_view, std::size_t>, 8> eq_keys{{
    {"lowcut", EqEffect::low_cut},
    {"lowgain", EqEffect::low_gain},
    {"lowfreq", EqEffect::low_freq},
    {"midgain", EqEffect::mid_gain},
    {"midfreq", EqEffect::mid_freq},
    {"midq", EqEffect::mid_q},
    {"highgain", EqEffect::high_gain},
    {"highfreq", EqEffect::high_freq},
}};
// The low cut's knob below this is OFF (its bottom, 20 Hz): the first 1.2%
// of its travel, so OFF is easy to reach by hand.
constexpr float eq_cut_snap_hz = 21.0f;

// An EQ tile's parameter (all but Mix), or none.
std::optional<std::size_t> eq_param(const FxSlotStatus& slot, std::size_t ctl) noexcept
{
    if (slot.type != EffectType::eq || ctl >= eq_ctls.size()) {
        return std::nullopt;
    }
    for (const auto& [key, p] : eq_keys) {
        if (key == eq_ctls[ctl].key) {
            return p;
        }
    }
    return std::nullopt;
}

bool eq_gain_param(std::size_t p) noexcept
{
    return p == EqEffect::low_gain || p == EqEffect::mid_gain || p == EqEffect::high_gain;
}

ValueSpec eq_spec(std::size_t p)
{
    using E = EqEffect;
    switch (p) {
    case E::low_cut: return ValueSpec{E::cut_off_hz, E::max_cut_hz, E::cut_off_hz, 0, Curve::exponential, "HZ"};
    case E::low_freq: return ValueSpec{E::min_low_hz, E::max_low_hz, E::default_low_hz, 0, Curve::exponential, "HZ"};
    case E::mid_freq: return ValueSpec{E::min_mid_hz, E::max_mid_hz, E::default_mid_hz, 0, Curve::exponential, "HZ"};
    case E::mid_q: return ValueSpec{E::min_q, E::max_q, E::default_q, 2, Curve::exponential, ""};
    case E::high_freq: return ValueSpec{E::min_high_hz, E::max_high_hz, E::default_high_hz, 0, Curve::exponential, "HZ"};
    default: break;
    }
    // The gains: bipolar, filled up or down from the 0 dB line; a double tap is 0 dB.
    return ValueSpec{-E::max_gain_db, E::max_gain_db, 0.0f, 1, Curve::linear, " DB", true};
}

// The head's gain: "L-3", "M+4", "H0".
std::string eq_head_gain(char band, float db)
{
    const int d = static_cast<int>(std::lround(std::clamp(db, -EqEffect::max_gain_db, EqEffect::max_gain_db)));
    return std::string(1, band) + (d > 0 ? "+" : "") + std::to_string(d);
}

// COMP (issue #257, ADR 0300 / 0301): one 3 x 2 at every width, THRESH
// RATIO KEY / ATTACK RELEASE MIX (what is played live; the channel COMP's
// first row), Makeup, Knee and KEY HPF at 400. KEY is a choice (its list,
// SELF and the tracks); the others are tiles. The keys are unique across the
// types ("mix" is every type's).
constexpr std::array<TfxCtlSpec, 9> comp_ctls{{
    {"thresh", "Thresh", K::tile, false, "Thr"},
    {"ratio", "Ratio", K::tile, false},
    {"key", "Key", K::choice, false},
    {"attack", "Attack", K::tile, false, "Atk"},
    {"release", "Release", K::tile, false, "Rel"},
    {"mix", "Mix", K::tile, false},
    {"makeup", "Makeup", K::tile, true, "Make"},
    {"knee", "Knee", K::tile, true},
    {"keyhpf", "Key HPF", K::tile, true, "HPF"},
}};
constexpr std::array<std::pair<std::string_view, std::size_t>, 8> comp_keys{{
    {"thresh", CompEffect::thresh},
    {"ratio", CompEffect::ratio},
    {"attack", CompEffect::attack},
    {"release", CompEffect::release},
    {"makeup", CompEffect::makeup},
    {"knee", CompEffect::knee},
    {"key", CompEffect::key},
    {"keyhpf", CompEffect::key_hpf},
}};
// KEY HPF's knob below this is OFF (its bottom, 20 Hz), as EQ's low cut.
constexpr float key_hpf_snap_hz = 21.0f;

bool is_comp(const FxSlotStatus& s) noexcept
{
    return s.type == EffectType::comp;
}

// A COMP control's parameter (all but Mix), or none.
std::optional<std::size_t> comp_param(const FxSlotStatus& slot, std::size_t ctl) noexcept
{
    if (!is_comp(slot) || ctl >= comp_ctls.size()) {
        return std::nullopt;
    }
    for (const auto& [key, p] : comp_keys) {
        if (key == comp_ctls[ctl].key) {
            return p;
        }
    }
    return std::nullopt;
}

// The channel COMP's knob of a COMP slot parameter 0..5 (CompParam's order).
EndCtl comp_end_ctl(std::size_t p) noexcept
{
    switch (p) {
    case CompEffect::ratio: return EndCtl::comp_ratio;
    case CompEffect::attack: return EndCtl::comp_attack;
    case CompEffect::release: return EndCtl::comp_release;
    case CompEffect::makeup: return EndCtl::comp_makeup;
    case CompEffect::knee: return EndCtl::comp_knee;
    default: break;
    }
    return EndCtl::comp_thresh;
}
static_assert(CompEffect::thresh == static_cast<std::size_t>(CompParam::threshold) &&
              CompEffect::ratio == static_cast<std::size_t>(CompParam::ratio) &&
              CompEffect::attack == static_cast<std::size_t>(CompParam::attack) &&
              CompEffect::release == static_cast<std::size_t>(CompParam::release) &&
              CompEffect::makeup == static_cast<std::size_t>(CompParam::makeup) &&
              CompEffect::knee == static_cast<std::size_t>(CompParam::knee));

ValueSpec comp_spec(std::size_t p)
{
    if (p == CompEffect::key_hpf) {
        return ValueSpec{CompEffect::hpf_off_hz, CompEffect::max_hpf_hz, CompEffect::hpf_off_hz, 0, Curve::exponential, "HZ"};
    }
    auto spec = end_ctl_value_spec(comp_end_ctl(p)); // the channel COMP's ranges and curves
    if (p == CompEffect::release) {
        spec.def = CompEffect::default_release_ms; // 120 ms (ADR 0300)
    }
    return spec;
}

// A COMP slot's parameter 0..5 clamped into its range, or its default (NaN).
float comp_value(const FxSlotStatus& s, std::size_t p)
{
    const auto spec = comp_spec(p);
    return std::clamp(param_or(s, p, spec.def), spec.min, spec.max);
}

// GATE (issue #336, ADR 0368 / 0383): one 3 x 2 as COMP's, in the order of
// use: THRESH ATTACK HOLD / RELEASE RANGE KEY; KEY HPF and Mix at 400. What
// COMP has too keeps COMP's key, so a control learned on a slot's Thresh or
// KEY works on whichever of the two is in it.
constexpr std::array<TfxCtlSpec, 8> gate_ctls{{
    {"thresh", "Thresh", K::tile, false, "Thr"},
    {"attack", "Attack", K::tile, false, "Atk"},
    {"hold", "Hold", K::tile, false},
    {"release", "Release", K::tile, false, "Rel"},
    {"range", "Range", K::tile, false, "Rng"},
    {"key", "Key", K::choice, false},
    {"keyhpf", "Key HPF", K::tile, true, "HPF"},
    {"mix", "Mix", K::tile, true},
}};
constexpr std::array<std::pair<std::string_view, std::size_t>, 7> gate_keys{{
    {"thresh", GateEffect::threshold},
    {"attack", GateEffect::attack},
    {"hold", GateEffect::hold},
    {"release", GateEffect::release},
    {"range", GateEffect::range},
    {"key", GateEffect::key},
    {"keyhpf", GateEffect::key_hpf},
}};
static_assert(CompEffect::key == engine::fx_key_param && GateEffect::key == engine::fx_key_param);
static_assert(CompEffect::key_hpf == GateEffect::key_hpf);

bool is_gate(const FxSlotStatus& s) noexcept
{
    return s.type == EffectType::gate;
}

// A GATE control's parameter (all but Mix), or none.
std::optional<std::size_t> gate_param(const FxSlotStatus& slot, std::size_t ctl) noexcept
{
    if (!is_gate(slot) || ctl >= gate_ctls.size()) {
        return std::nullopt;
    }
    for (const auto& [key, p] : gate_keys) {
        if (key == gate_ctls[ctl].key) {
            return p;
        }
    }
    return std::nullopt;
}

ValueSpec gate_spec(std::size_t p)
{
    using G = GateEffect;
    switch (p) {
    case G::attack: return ValueSpec{G::min_attack_ms, G::max_attack_ms, G::default_attack_ms, 1, Curve::exponential, "MS"};
    case G::hold: return ValueSpec{0.0f, G::max_hold_ms, G::default_hold_ms, 0, Curve::linear, "MS"};
    case G::release: return ValueSpec{G::min_release_ms, G::max_release_ms, G::default_release_ms, 0, Curve::exponential, "MS"};
    case G::range: return ValueSpec{G::min_db, 0.0f, G::default_range_db, 1, Curve::linear, " DB"};
    case G::key_hpf: return comp_spec(CompEffect::key_hpf); // COMP's
    default: break;
    }
    return ValueSpec{G::min_db, 0.0f, G::default_threshold_db, 1, Curve::linear, " DB"};
}

// A GATE slot's parameter (not KEY) clamped into its range, or its default (NaN).
float gate_value(const FxSlotStatus& s, std::size_t p)
{
    const auto spec = gate_spec(p);
    return std::clamp(param_or(s, p, spec.def), spec.min, spec.max);
}

// CHOP (issue #338, ADR 0369 / 0387): one row of tiles under its 16 steps, by
// how much they are played: RATE PATTERN DEPTH (and SWING where four fit, a
// 256 px slot); SMOOTH and Mix at 400. RATE, DEPTH and Mix keep TREMOLO's keys.
constexpr std::array<TfxCtlSpec, 6> chop_ctls{{
    {"rate", "Rate", K::tile, false},
    {"pattern", "Pattern", K::tile, false, "Pat"},
    {"depth", "Depth", K::tile, false},
    {"swing", "Swing", K::tile, false},
    {"smooth", "Smooth", K::tile, true, "Smth"},
    {"mix", "Mix", K::tile, true},
}};
constexpr std::array<std::size_t, 5> chop_params{ChopEffect::rate, ChopEffect::pattern, ChopEffect::depth,
                                                 ChopEffect::swing, ChopEffect::smooth}; // by chop_ctls, before Mix

// A CHOP control's parameter (all but Mix), or none.
std::optional<std::size_t> chop_param(const FxSlotStatus& slot, std::size_t ctl) noexcept
{
    if (slot.type != EffectType::chop || ctl >= chop_params.size()) {
        return std::nullopt;
    }
    return chop_params[ctl];
}

// RATE and PATTERN by index, DEPTH and SWING in %, SMOOTH in ms.
ValueSpec chop_spec(std::size_t p)
{
    using C = ChopEffect;
    switch (p) {
    case C::rate:
        return ValueSpec{0.0f, static_cast<float>(C::rate_count - 1), static_cast<float>(C::default_rate), 0, Curve::linear, ""};
    case C::pattern:
        return ValueSpec{0.0f, static_cast<float>(C::pattern_count - 1), static_cast<float>(C::default_pattern), 0,
                         Curve::linear, ""};
    case C::swing: return ValueSpec{0.0f, C::max_swing * 100.0f, 0.0f, 0, Curve::linear, "%"};
    case C::smooth: return ValueSpec{C::min_smooth_ms, C::max_smooth_ms, C::default_smooth_ms, 1, Curve::exponential, "MS"};
    default: break;
    }
    return ValueSpec{0.0f, 100.0f, C::default_depth * 100.0f, 0, Curve::linear, "%"};
}

// A CHOP slot's parameter in its tile's units, clamped, or its default (NaN).
float chop_value(const FxSlotStatus& s, std::size_t p)
{
    if (p == ChopEffect::rate) {
        return static_cast<float>(ChopEffect::rate_of(s.params));
    }
    if (p == ChopEffect::pattern) {
        return static_cast<float>(ChopEffect::pattern_of(s.params));
    }
    const auto spec = chop_spec(p);
    const float scale = p == ChopEffect::smooth ? 1.0f : 100.0f;
    return std::clamp(param_or(s, p, spec.def / scale) * scale, spec.min, spec.max);
}

// In parameter order: LO-FI's control k (before Mix) is its parameter k.
static_assert(engine::LofiEffect::age == 0 && engine::LofiEffect::drive == 3 && engine::LofiEffect::high_pass == 7);

// A LO-FI tile's parameter (all but Mix), or none.
std::optional<std::size_t> lofi_param(const FxSlotStatus& slot, std::size_t ctl) noexcept
{
    if (slot.type != EffectType::lofi || ctl >= lofi_ctls.size() || lofi_ctls[ctl].key == "mix") {
        return std::nullopt;
    }
    return ctl;
}

// "44HZ", "640HZ", "4.2K", "20.0K": short enough for a 44 px tile (as hz_text).
std::string lofi_hz_text(float hz)
{
    if (hz < 999.5f) {
        return std::to_string(static_cast<int>(std::lround(hz))) + "HZ";
    }
    return fixed(hz / 1000.0f, 1) + "K";
}

std::string_view key_of(EffectType type, std::size_t ctl) noexcept
{
    const auto specs = track_fx_controls(type);
    return ctl < specs.size() ? specs[ctl].key : std::string_view{};
}

bool known_key(std::string_view key) noexcept
{
    for (const auto type : track_fx_addable) {
        for (const auto& s : track_fx_controls(type)) {
            if (s.key == key) {
                return true;
            }
        }
    }
    return false;
}

bool is_tile_key(std::string_view key) noexcept
{
    for (const auto type : track_fx_addable) {
        for (const auto& s : track_fx_controls(type)) {
            if (s.key == key) {
                return s.kind == K::tile;
            }
        }
    }
    return false;
}

std::optional<std::size_t> number(std::string_view s) noexcept
{
    std::size_t v = 0;
    const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || p != s.data() + s.size()) {
        return std::nullopt;
    }
    return v;
}

// TREMOLO's and AUTOPAN's Rate Mode (the same index).
constexpr int rate_mode_free = 1;
static_assert(TremoloEffect::rate_mod == 2 && AutopanEffect::rate_mod == TremoloEffect::rate_mod &&
              AutopanEffect::rate_mode_count == TremoloEffect::rate_mode_count);

bool tremolo_free(const FxSlotStatus& s) noexcept
{
    return track_fx_rate_mode(s) == rate_mode_free;
}

// TREMOLO's or AUTOPAN's rate settings (issue #215: the same tiles, their own ranges).
bool is_autopan(const FxSlotStatus& s) noexcept
{
    return s.type == EffectType::autopan;
}

float rate_min_hz(const FxSlotStatus& s) noexcept
{
    return is_autopan(s) ? AutopanEffect::min_hz : TremoloEffect::min_hz;
}

float rate_max_hz(const FxSlotStatus& s) noexcept
{
    return is_autopan(s) ? AutopanEffect::max_hz : TremoloEffect::max_hz;
}

int division_count_of(const FxSlotStatus& s) noexcept
{
    return is_autopan(s) ? AutopanEffect::division_count : TremoloEffect::division_count;
}

std::span<const SyncRate> sync_rates_of(const FxSlotStatus& s) noexcept
{
    return is_autopan(s) ? autopan_sync_rates() : tremolo_sync_rates();
}

const char* division_name_of(const FxSlotStatus& s, int division, int feel) noexcept
{
    return is_autopan(s) ? AutopanEffect::division_name(division, feel) : TremoloEffect::division_name(division, feel);
}

int division_of(const FxSlotStatus& s) noexcept
{
    return iparam(s, TremoloEffect::division, 0, division_count_of(s) - 1);
}

int feel_of(const FxSlotStatus& s) noexcept
{
    return iparam(s, TremoloEffect::feel, 0, TremoloEffect::feel_count - 1);
}

std::string tremolo_rate_text(const FxSlotStatus& s, ModSettingsSpan modulators)
{
    if (track_fx_rate_mod(s)) {
        return rate_source_text(s.rate_source, modulators); // issue #305
    }
    if (tremolo_free(s)) {
        return fixed(std::clamp(param(s, TremoloEffect::free_hz), rate_min_hz(s), rate_max_hz(s)), 2) + " HZ";
    }
    return division_name_of(s, division_of(s), feel_of(s));
}

// The 15 (TREMOLO) or 24 (AUTOPAN) divisions and feels, slowest first.
template <class Fx>
std::span<const SyncRate> sorted_rates() noexcept
{
    static const auto rates = [] {
        std::array<SyncRate, Fx::division_count * Fx::feel_count> r{};
        std::size_t n = 0;
        for (int d = 0; d < Fx::division_count; ++d) {
            for (int f = 0; f < Fx::feel_count; ++f) {
                r[n++] = SyncRate{d, f};
            }
        }
        std::stable_sort(r.begin(), r.end(), [](const SyncRate& a, const SyncRate& b) {
            return Fx::cycle_beats(a.division, a.feel) > Fx::cycle_beats(b.division, b.feel);
        });
        return r;
    }();
    return rates;
}

int step_in(std::span<const SyncRate> rates, int division, int feel) noexcept
{
    for (std::size_t i = 0; i < rates.size(); ++i) {
        if (rates[i].division == division && rates[i].feel == feel) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

float tone_to_hz(float tone) noexcept
{
    return DistortionEffect::min_tone_hz * std::pow(40.0f, std::clamp(tone, 0.0f, 1.0f));
}

float hz_to_tone(float hz) noexcept
{
    return std::clamp(std::log(std::max(hz, 1.0f) / DistortionEffect::min_tone_hz) / std::log(40.0f), 0.0f, 1.0f);
}

std::string crush_rate_text(float factor, double rate)
{
    return hz_text(rate / std::clamp(static_cast<double>(factor), 1.0, 64.0));
}

const char* comp_key(EndCtl c) noexcept
{
    switch (c) {
    case EndCtl::comp_thresh: return "comp_thresh";
    case EndCtl::comp_ratio: return "comp_ratio";
    case EndCtl::comp_makeup: return "comp_makeup";
    case EndCtl::comp_attack: return "comp_attack";
    case EndCtl::comp_release: return "comp_release";
    case EndCtl::comp_knee: return "comp_knee";
    case EndCtl::level: return "level";
    case EndCtl::pan: return "pan";
    case EndCtl::count: break;
    }
    return "";
}

} // namespace

int track_fx_rate_mode(const FxSlotStatus& s) noexcept
{
    return engine::effect_has_rate_source(s.type)
               ? iparam(s, TremoloEffect::rate_mode, 0, TremoloEffect::rate_mode_count - 1)
               : 0;
}

bool track_fx_rate_mod(const FxSlotStatus& s) noexcept
{
    return track_fx_rate_mode(s) == TremoloEffect::rate_mod;
}

std::string track_fx_name(EffectType type)
{
    switch (type) {
    case EffectType::tremolo: return "TREMOLO";
    case EffectType::distortion: return "DISTORTION";
    case EffectType::bitcrusher: return "BITCRUSHER";
    case EffectType::filter: return "FILTER";
    case EffectType::lofi: return "LO-FI";
    case EffectType::autopan: return "AUTOPAN";
    case EffectType::delay: return "DELAY";   // issue #220
    case EffectType::reverb: return "REVERB"; // issue #220
    case EffectType::eq: return "EQ"; // issue #228
    case EffectType::comp: return "COMP"; // issue #257
    case EffectType::gate: return "GATE"; // issue #335
    case EffectType::chop: return "CHOP"; // issue #337
    case EffectType::pass_through: return "TEST";
    case EffectType::none: break;
    }
    return {};
}

std::string track_fx_code(EffectType type)
{
    switch (type) {
    case EffectType::tremolo: return "TRM";
    case EffectType::distortion: return "DST";
    case EffectType::bitcrusher: return "CRS";
    case EffectType::filter: return "FLT";
    case EffectType::lofi: return "LOF";
    case EffectType::autopan: return "PAN";
    case EffectType::delay: return "DLY";
    case EffectType::reverb: return "RVB";
    case EffectType::eq: return "EQ";
    case EffectType::comp: return "CMP";
    case EffectType::gate: return "GTE";
    case EffectType::chop: return "CHP";
    case EffectType::pass_through: return "TST";
    case EffectType::none: break;
    }
    return {};
}

std::string track_fx_page_name(std::size_t page)
{
    return page == 0 ? "1-4" : "5-8";
}

std::size_t track_fx_count(const engine::FxChainStatus& chain) noexcept
{
    return static_cast<std::size_t>(std::count_if(chain.slots.begin(), chain.slots.end(), [](const FxSlotStatus& s) {
        return s.type != EffectType::none;
    }));
}

bool track_fx_dynamics(EffectType type) noexcept
{
    return type == EffectType::comp || type == EffectType::gate;
}

// ---------------------------------------------------------------------------
// The KEY of COMP (issue #257) and GATE (issue #336)

std::vector<FxKeyOption> fx_key_options(EffectType type, const TrackList& row, std::size_t own_track)
{
    std::vector<FxKeyOption> out;
    out.reserve(fx_key_option_count);
    if (type == EffectType::gate) { // first: the default, a gated reverb's (ADR 0383)
        FxKeyOption dry;
        dry.key = engine::fx_key_dry;
        dry.label = "DRY";
        out.push_back(dry);
    }
    FxKeyOption self;
    self.label = "SELF";
    out.push_back(self);
    std::array<bool, max_tracks> listed{};
    for (std::size_t pos = 0; pos < row.count(); ++pos) {
        const auto t = row.engine_track(pos);
        if (t >= max_tracks || listed[t]) {
            continue;
        }
        listed[t] = true;
        FxKeyOption o;
        o.key = static_cast<int>(t) + 1;
        o.label = "T" + track_number(pos);
        o.name = row.name(pos);
        o.colour = row.colour(t);
        o.state = t == own_track ? FxKeyOption::State::own : FxKeyOption::State::pick;
        out.push_back(std::move(o));
    }
    for (std::size_t t = 0; t < max_tracks; ++t) {
        if (!listed[t]) {
            FxKeyOption o;
            o.key = static_cast<int>(t) + 1;
            o.colour = row.colour(t);
            o.state = FxKeyOption::State::unused;
            out.push_back(std::move(o));
        }
    }
    return out;
}

std::vector<int> fx_key_choices(EffectType type, const TrackList& row, std::size_t own_track)
{
    std::vector<int> out;
    for (const auto& o : fx_key_options(type, row, own_track)) {
        if (o.state == FxKeyOption::State::pick) {
            out.push_back(o.key);
        }
    }
    return out;
}

int fx_key(const FxSlotStatus& slot) noexcept
{
    const float def = static_cast<float>(is_gate(slot) ? engine::fx_key_dry : engine::fx_key_self);
    return engine::effect_key_source(slot.type, param_or(slot, engine::fx_key_param, def));
}

int fx_key_shown(const FxSlotStatus& slot, std::size_t own_track) noexcept
{
    const int key = fx_key(slot);
    return own_track < max_tracks && key == static_cast<int>(own_track) + 1 ? engine::fx_key_self : key;
}

std::string fx_key_label(int key, const TrackList* row)
{
    if (key == engine::fx_key_dry) {
        return "DRY"; // issue #336
    }
    if (key <= engine::fx_key_self || key > engine::fx_key_tracks) {
        return "SELF";
    }
    const auto t = static_cast<std::size_t>(key - 1);
    if (row != nullptr) {
        if (const auto pos = row->position_of(t)) {
            return "T" + track_number(*pos);
        }
    }
    return "T" + track_number(t);
}

std::string fx_key_hpf_text(float hz)
{
    return !(hz >= key_hpf_snap_hz) ? std::string("OFF") : lofi_hz_text(std::min(hz, CompEffect::max_hpf_hz));
}

std::string fx_key_title(EffectType type)
{
    return type == EffectType::gate ? "THE SOUND THAT OPENS IT" : "THE SOUND THAT PUSHES IT DOWN";
}

std::string fx_key_caption(EffectType type, const FxKeyOption& option)
{
    if (option.key == engine::fx_key_dry) {
        return "THIS TRACK, NO FX";
    }
    if (option.key == engine::fx_key_self) {
        return type == EffectType::gate ? "THIS SLOT'S INPUT" : "ITS OWN INPUT";
    }
    return option.name;
}

std::string fx_gr_text(float gr_db)
{
    const float gr = std::clamp(gr_db == gr_db ? gr_db : 0.0f, 0.0f, 99.9f);
    return gr >= 0.05f ? "GR -" + fixed(gr, 1) : std::string("GR 0.0");
}

// ---------------------------------------------------------------------------
// Meters

SegmentMeter segment_meter(float peak) noexcept
{
    SegmentMeter m;
    if (!(peak > 0.0f)) {
        return m;
    }
    const float db = 20.0f * std::log10(peak);
    m.over = peak > 1.0f;
    // 7 segments of 6 dB up to 0 dB: the first from -42 dB.
    m.lit = std::clamp(static_cast<int>(std::floor((db + 42.0f) / 6.0f)) + 1, 0, 7);
    return m;
}

float meter_fill(float peak) noexcept
{
    if (!(peak > 0.0f)) {
        return 0.0f;
    }
    return std::clamp((20.0f * std::log10(peak) + 60.0f) / 60.0f, 0.0f, 1.0f);
}

std::string peak_text(float peak)
{
    if (!(peak > 1.0e-6f)) {
        return "-INF";
    }
    return signed_fixed(20.0 * std::log10(static_cast<double>(peak)), 1);
}

// ---------------------------------------------------------------------------
// Controls

std::span<const TfxCtlSpec> track_fx_controls(EffectType type) noexcept
{
    switch (type) {
    case EffectType::tremolo: return tremolo_ctls;
    case EffectType::distortion: return distortion_ctls;
    case EffectType::bitcrusher: return bitcrusher_ctls;
    case EffectType::filter: return filter_ctls;
    case EffectType::lofi: return lofi_ctls;
    case EffectType::autopan: return tremolo_ctls; // issue #215: the same tiles
    case EffectType::delay: return delay_ctls;     // issue #220
    case EffectType::reverb: return reverb_ctls;
    case EffectType::eq: return eq_ctls;           // issue #228
    case EffectType::comp: return comp_ctls;       // issue #257
    case EffectType::gate: return gate_ctls;       // issue #336
    case EffectType::chop: return chop_ctls;       // issue #338
    default: break;
    }
    return {};
}

int track_fx_grid_columns(EffectType type) noexcept
{
    // EQ (issue #228, ADR 0255): LOW, MID, HIGH over their frequencies.
    // COMP (issue #257): THRESH RATIO KEY over ATTACK RELEASE MIX.
    // GATE (issue #336): THRESH ATTACK HOLD over RELEASE RANGE KEY.
    // CHOP (issue #338): one row, as many as fit at 44 px.
    if (type == EffectType::chop) {
        return 4;
    }
    return type == EffectType::delay || type == EffectType::reverb || type == EffectType::eq || track_fx_dynamics(type) ? 3 : 0;
}

std::size_t track_fx_main_count(EffectType type) noexcept
{
    const auto specs = track_fx_controls(type);
    return static_cast<std::size_t>(std::count_if(specs.begin(), specs.end(), [](const TfxCtlSpec& s) { return !s.second; }));
}

std::optional<std::size_t> track_fx_control_index(EffectType type, std::string_view key) noexcept
{
    const auto specs = track_fx_controls(type);
    for (std::size_t i = 0; i < specs.size(); ++i) {
        if (specs[i].key == key) {
            return i;
        }
    }
    return std::nullopt;
}

std::vector<std::string> track_fx_ctl_choices(EffectType type, std::size_t ctl)
{
    const auto key = key_of(type, ctl);
    std::vector<std::string> out;
    const auto add = [&](auto names) {
        for (const auto n : names) {
            out.emplace_back(n);
        }
    };
    if (key == "key") {
        // Issue #257: COMP's KEY by its value, SELF and T01..T16 by the engine
        // track (the tab lists the TRACKS row's: fx_key_options).
        out.emplace_back("SELF");
        for (std::size_t t = 0; t < max_tracks; ++t) {
            out.push_back("T" + track_number(t));
        }
        if (type == EffectType::gate) {
            out.emplace_back("DRY"); // 17 (issue #336)
        }
    } else if (key == "shape" && type == EffectType::autopan) {
        add(pan_shape_names); // issue #215: TREMOLO's five and RANDOM
    } else if (key == "shape") {
        add(shape_names);
    } else if (key == "ratemode") {
        out = {"SYNC", "FREE"};
        if (engine::effect_has_rate_source(type)) {
            out.emplace_back("MOD"); // issue #305; DELAY has none (ADR 0348)
        }
    } else if (key == "launch") {
        out = {"RESTART", "RUN ON"};
    } else if (key == "type") {
        add(type_names);
    } else if (key == "autogain" || key == "dither") {
        out = {"OFF", "ON"};
    } else if (key == "mode") {
        add(mode_names);
    } else if (key == "slope") {
        out = {"12 DB", "24 DB"};
    } else if (key == "ping") { // issue #220
        out = {"ST", "PING"};
    } else if (key == "tail") {
        out = {"OFF", "ON"};
    } else if (key == "freeze") {
        out = {"FREEZE", "FROZEN"};
    }
    return out;
}

std::span<const SyncRate> tremolo_sync_rates() noexcept
{
    return sorted_rates<TremoloEffect>();
}

int tremolo_rate_step(int division, int feel) noexcept
{
    return step_in(tremolo_sync_rates(), division, feel);
}

std::span<const SyncRate> autopan_sync_rates() noexcept
{
    return sorted_rates<AutopanEffect>();
}

int autopan_rate_step(int division, int feel) noexcept
{
    return step_in(autopan_sync_rates(), division, feel);
}

int delay_rate_step(int rate_index) noexcept
{
    const int r = std::clamp(rate_index, 0, DelayEffect::rate_count - 1);
    return tremolo_rate_step(r / TremoloEffect::feel_count, r % TremoloEffect::feel_count);
}

int delay_rate_index(int step) noexcept
{
    const auto rates = tremolo_sync_rates();
    const auto& r = rates[static_cast<std::size_t>(std::clamp(step, 0, static_cast<int>(rates.size()) - 1))];
    return r.division * TremoloEffect::feel_count + r.feel;
}

namespace {

// DELAY's and REVERB's tiles (issue #220), before the keys the other types share.
std::optional<ValueSpec> delay_reverb_spec(const FxSlotStatus& slot, std::string_view key)
{
    if (is_delay(slot)) {
        if (key == "rate") {
            if (delay_free(slot)) {
                return ValueSpec{DelayEffect::min_ms, DelayEffect::max_ms, DelayEffect::default_ms, 0, Curve::exponential, "MS"};
            }
            return ValueSpec{0.0f, static_cast<float>(DelayEffect::rate_count - 1),
                             static_cast<float>(delay_rate_step(DelayEffect::default_rate)), 0, Curve::linear, ""};
        }
        if (key == "feedback") {
            return ValueSpec{0.0f, DelayEffect::max_feedback * 100.0f, DelayEffect::default_feedback * 100.0f, 0,
                             Curve::linear, "%"};
        }
        if (key == "hp" || key == "lp") {
            return ValueSpec{DelayEffect::min_hz, DelayEffect::max_hz,
                             key == "hp" ? DelayEffect::default_hp_hz : DelayEffect::default_lp_hz, 0, Curve::exponential, "HZ"};
        }
    }
    if (is_reverb(slot)) {
        if (key == "size") {
            return ValueSpec{0.0f, 100.0f, 50.0f, 0, Curve::linear, "%"};
        }
        if (key == "decay") {
            return ValueSpec{reverb_min_decay, reverb_max_decay, 2.0f, 1, Curve::exponential, "S"};
        }
        if (key == "pre") {
            return ValueSpec{0.0f, reverb_max_pre, 10.0f, 0, Curve::linear, "MS"};
        }
        if (key == "damp") {
            return ValueSpec{0.0f, 100.0f, 40.0f, 0, Curve::linear, "%"};
        }
        if (key == "width") {
            return ValueSpec{0.0f, 100.0f, 100.0f, 0, Curve::linear, "%"};
        }
    }
    return std::nullopt;
}

} // namespace

ValueSpec track_fx_ctl_value_spec(const FxSlotStatus& slot, std::size_t ctl)
{
    const auto key = key_of(slot.type, ctl);
    if (const auto s = delay_reverb_spec(slot, key)) {
        return *s;
    }
    if (lofi_param(slot, ctl)) {
        return ValueSpec{0.0f, 100.0f, 0.0f, 0, Curve::linear, "%"}; // 0 neutral (0225)
    }
    if (const auto p = eq_param(slot, ctl)) {
        return eq_spec(*p); // issue #228: in their units, Hz, dB, Q
    }
    if (const auto p = comp_param(slot, ctl); p && *p != CompEffect::key) {
        return comp_spec(*p); // issue #257: the channel COMP's; KEY HPF in Hz, OFF at its bottom
    }
    if (const auto p = gate_param(slot, ctl); p && *p != GateEffect::key) {
        return gate_spec(*p); // issue #336
    }
    if (const auto p = chop_param(slot, ctl)) {
        return chop_spec(*p); // issue #338
    }
    if (key == "rate" && track_fx_rate_mod(slot)) {
        return rate_source_spec(); // issue #305: M1..M16
    }
    if (key == "rate") {
        const bool pan = is_autopan(slot);
        if (tremolo_free(slot)) {
            return ValueSpec{rate_min_hz(slot), rate_max_hz(slot), pan ? AutopanEffect::default_hz : 4.0f, 2,
                             Curve::exponential, "HZ"};
        }
        const auto last = static_cast<float>(sync_rates_of(slot).size() - 1);
        const int def = pan ? autopan_rate_step(AutopanEffect::default_division, 0) : tremolo_rate_step(2, 0);
        return ValueSpec{0.0f, last, static_cast<float>(def), 0, Curve::linear, ""};
    }
    if (key == "depth") {
        return ValueSpec{0.0f, 100.0f, 50.0f, 0, Curve::linear, "%"};
    }
    if (key == "phase") {
        // TREMOLO: the right side's lead (0..180); AUTOPAN: the cycle's offset (0..360).
        return ValueSpec{0.0f, is_autopan(slot) ? AutopanEffect::max_phase_degrees : TremoloEffect::max_stereo_degrees,
                         0.0f, 0, Curve::linear, " DEG"};
    }
    if (key == "mix") {
        // A new slot's Mix (DELAY 30%, REVERB 25%, the others 100%: ADR 0252).
        return ValueSpec{0.0f, 100.0f, engine::default_effect_mix(slot.type) * 100.0f, 0, Curve::linear, "%"};
    }
    if (key == "drive") {
        return ValueSpec{0.0f, DistortionEffect::max_drive_db, 12.0f, 1, Curve::linear, ""};
    }
    if (key == "tone") {
        return ValueSpec{DistortionEffect::min_tone_hz, DistortionEffect::max_tone_hz, tone_to_hz(0.8f), 0,
                         Curve::exponential, "HZ"};
    }
    if (key == "out") {
        return ValueSpec{DistortionEffect::min_output_db, DistortionEffect::max_output_db, 0.0f, 1, Curve::linear, ""};
    }
    if (key == "bits") {
        return ValueSpec{1.0f, 16.0f, 8.0f, 0, Curve::linear, ""};
    }
    if (key == "down") {
        return ValueSpec{BitcrusherEffect::min_downsample, BitcrusherEffect::max_downsample, 4.0f, 1,
                         Curve::exponential, "X"};
    }
    if (key == "cutoff") {
        return ValueSpec{FilterEffect::min_cutoff_hz, FilterEffect::max_cutoff_hz, FilterEffect::default_cutoff_hz, 0,
                         Curve::exponential, "HZ"};
    }
    if (key == "reso") {
        return ValueSpec{0.0f, 1.0f, 0.0f, 2, Curve::linear, ""};
    }
    return ValueSpec{};
}

std::optional<std::string> track_fx_value_text(const FxSlotStatus& slot, std::size_t ctl, float value, double sample_rate,
                                               ModSettingsSpan modulators)
{
    const auto key = key_of(slot.type, ctl);
    if (is_delay(slot)) { // issue #220: "1/8D" or "375MS"; HP / LP in Hz, OFF at their ends
        if (key == "rate") {
            if (delay_free(slot)) {
                return std::to_string(static_cast<int>(std::lround(std::clamp(value, DelayEffect::min_ms, DelayEffect::max_ms)))) +
                       "MS";
            }
            return std::string(DelayEffect::rate_name(delay_rate_index(static_cast<int>(std::lround(value)))));
        }
        if (key == "hp" || key == "lp") {
            const float hz = std::clamp(value, DelayEffect::min_hz, DelayEffect::max_hz);
            return delay_filter_off(key == "hp", hz) ? std::string("OFF") : lofi_hz_text(hz);
        }
        return std::nullopt;
    }
    if (is_reverb(slot)) { // issue #220: "2.0S", "10MS"
        if (key == "decay") {
            return decay_text(std::clamp(value, reverb_min_decay, reverb_max_decay)) + "S";
        }
        if (key == "pre") {
            return std::to_string(static_cast<int>(std::lround(std::clamp(value, 0.0f, reverb_max_pre)))) + "MS";
        }
        return std::nullopt;
    }
    if (const auto p = comp_param(slot, ctl)) { // issue #257: "-18.0 DB", "4.0:1", "10MS", "+4.0 DB", "OFF"
        switch (*p) {
        case CompEffect::key_hpf: return fx_key_hpf_text(value);
        case CompEffect::thresh:
        case CompEffect::knee: return format_value(comp_spec(*p), value) + " DB";
        case CompEffect::makeup: return signed_fixed(std::clamp(value, 0.0f, 24.0f), 1) + " DB";
        case CompEffect::ratio: return fixed(std::clamp(value, 1.0f, 20.0f), 1) + ":1";
        default: return end_ctl_value_text(comp_end_ctl(*p), value);
        }
    }
    if (const auto p = gate_param(slot, ctl)) { // issue #336: "-30.0 DB", "0.5MS", "120MS", "1.20S", "OFF"
        const auto spec = gate_spec(*p);
        const float v = std::clamp(value, spec.min, spec.max);
        switch (*p) {
        case GateEffect::key_hpf: return fx_key_hpf_text(v);
        case GateEffect::threshold:
        case GateEffect::range: return fixed(v, 1) + " DB";
        case GateEffect::hold: return fixed(v, 0) + "MS";
        default: return end_ctl_value_text(*p == GateEffect::attack ? EndCtl::comp_attack : EndCtl::comp_release, v);
        }
    }
    if (const auto p = chop_param(slot, ctl)) { // issue #338: "1/16T", "TRESILLO", "62%", "5.0MS", "12MS"
        const auto spec = chop_spec(*p);
        const float v = std::clamp(value, spec.min, spec.max);
        switch (*p) {
        case ChopEffect::rate: return ChopEffect::rate_name(static_cast<int>(std::lround(v)));
        case ChopEffect::pattern: return ChopEffect::pattern_name(static_cast<int>(std::lround(v)));
        case ChopEffect::smooth: return fixed(v, v < 9.95f ? 1 : 0) + "MS";
        default: return fixed(v, 0) + "%";
        }
    }
    if (slot.type == EffectType::distortion && (key == "drive" || key == "out")) { // issue #369: "+18.0 DB", "-6.0 DB"
        const auto spec = track_fx_ctl_value_spec(slot, ctl);
        return signed_fixed(std::clamp(value, spec.min, spec.max), 1) + " DB";
    }
    if (key == "lowpass" || key == "highpass") {
        return lofi_band_text(key == "lowpass", value / 100.0f);
    }
    if (const auto p = eq_param(slot, ctl)) { // issue #228
        if (*p == EqEffect::low_cut) {
            return eq_cut_text(value);
        }
        if (*p == EqEffect::mid_q) {
            return eq_q_text(value);
        }
        return eq_gain_param(*p) ? eq_gain_text(value) : eq_hz_text(value);
    }
    if (key == "rate" && track_fx_rate_mod(slot)) {
        return rate_source_text(rate_source_at(value), modulators); // issue #305
    }
    if (key == "rate" && !tremolo_free(slot)) {
        const auto rates = sync_rates_of(slot);
        const auto i = static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(value)), 0,
                                                           static_cast<int>(rates.size()) - 1));
        if (is_autopan(slot) && rates[i].feel != 0 && rates[i].division < 3) {
            // A 46 px tile holds 6 characters: "2 BARS D" reads "2BAR D" (issue #215).
            return std::to_string(4 >> rates[i].division) + "BAR " + (rates[i].feel == 1 ? "T" : "D");
        }
        return division_name_of(slot, rates[i].division, rates[i].feel);
    }
    if (key == "phase" && value >= 99.5f) {
        return std::to_string(static_cast<int>(std::lround(value))) + "DEG"; // "180DEG": 6 characters fit a tile
    }
    if (key == "rate") {
        return fixed(value, 2) + "HZ";
    }
    if (key == "down") {
        return crush_rate_text(value, sample_rate);
    }
    if (key == "tone" || key == "cutoff") {
        return hz_text(value);
    }
    if (key == "bits") {
        const int b = static_cast<int>(std::lround(value));
        return (b < 10 ? "0" : "") + std::to_string(b) + " BIT";
    }
    return std::nullopt;
}

std::string fit_tile_text(std::string text, int tile_w)
{
    constexpr std::string_view db = " DB";
    if (tile_w < 56 && text.size() > db.size() && std::string_view(text).ends_with(db)) {
        text.resize(text.size() - db.size());
    }
    return text;
}

TfxCtlState track_fx_ctl_state(const FxSlotStatus& slot, std::size_t ctl)
{
    TfxCtlState s;
    const auto key = key_of(slot.type, ctl);
    if (key == "mix") {
        s.value = slot.mix * 100.0f;
        return s;
    }
    if (is_delay(slot)) { // issue #220
        if (key == "rate") {
            s.value = delay_free(slot) ? delay_free_ms(slot) : static_cast<float>(delay_rate_step(delay_rate_of(slot)));
        } else if (key == "feedback") {
            s.value = delay_feedback(slot) * 100.0f;
        } else if (key == "hp") {
            s.value = delay_hz(slot, DelayEffect::hp_hz);
        } else if (key == "lp") {
            s.value = delay_hz(slot, DelayEffect::lp_hz);
        } else if (key == "ping") {
            s.index = switch_on(slot, DelayEffect::ping_pong, false) ? 1 : 0;
        } else if (key == "ratemode") {
            s.index = delay_free(slot) ? 1 : 0;
        } else if (key == "tail") {
            s.index = switch_on(slot, DelayEffect::tail_on_stop, true) ? 1 : 0;
        }
        return s;
    }
    if (is_reverb(slot)) {
        if (key == "size") {
            s.value = reverb_unit(slot, ReverbEffect::size, 0.5f) * 100.0f;
        } else if (key == "decay") {
            s.value = reverb_decay(slot);
        } else if (key == "pre") {
            s.value = reverb_pre(slot);
        } else if (key == "damp") {
            s.value = reverb_unit(slot, ReverbEffect::damp, 0.4f) * 100.0f;
        } else if (key == "width") {
            s.value = reverb_unit(slot, ReverbEffect::width, 1.0f) * 100.0f;
        } else if (key == "freeze") {
            s.index = switch_on(slot, ReverbEffect::freeze, false) ? 1 : 0;
        } else if (key == "tail") {
            s.index = switch_on(slot, ReverbEffect::tail_on_stop, true) ? 1 : 0;
        }
        return s;
    }
    if (const auto p = eq_param(slot, ctl)) { // issue #228: in their units
        const auto spec = eq_spec(*p);
        s.value = std::clamp(param(slot, *p), spec.min, spec.max);
        return s;
    }
    if (const auto p = comp_param(slot, ctl)) { // issue #257: in their units; KEY by its value
        if (*p == CompEffect::key) {
            s.index = fx_key(slot);
        } else {
            s.value = comp_value(slot, *p);
        }
        return s;
    }
    if (const auto p = gate_param(slot, ctl)) { // issue #336: as COMP's
        if (*p == GateEffect::key) {
            s.index = fx_key(slot);
        } else {
            s.value = gate_value(slot, *p);
        }
        return s;
    }
    if (const auto p = chop_param(slot, ctl)) { // issue #338
        s.value = chop_value(slot, *p);
        return s;
    }
    // Issue #305 (ADR 0348): what MOD doesn't use.
    s.dim = track_fx_rate_mod(slot) && (key == "shape" || key == "phase" || key == "launch");
    if (const auto p = lofi_param(slot, ctl)) {
        s.value = std::clamp(param(slot, *p), 0.0f, 1.0f) * 100.0f;
    } else if (key == "rate" && track_fx_rate_mod(slot)) {
        s.value = static_cast<float>(slot.rate_source);
    } else if (key == "rate") {
        s.value = tremolo_free(slot) ? std::clamp(param(slot, TremoloEffect::free_hz), rate_min_hz(slot), rate_max_hz(slot))
                                     : static_cast<float>(step_in(sync_rates_of(slot), division_of(slot), feel_of(slot)));
    } else if (key == "depth") {
        s.value = param(slot, TremoloEffect::depth) * 100.0f;
    } else if (key == "shape") {
        s.index = iparam(slot, TremoloEffect::shape, 0,
                         (is_autopan(slot) ? AutopanEffect::shape_count : TremoloEffect::shape_count) - 1);
    } else if (key == "phase") {
        s.value = param(slot, TremoloEffect::stereo_phase);
    } else if (key == "mix") {
        s.value = slot.mix * 100.0f;
    } else if (key == "ratemode") {
        s.index = track_fx_rate_mode(slot);
    } else if (key == "launch") {
        s.index = param(slot, TremoloEffect::on_scene_launch) >= 0.5f ? 0 : 1;
    } else if (key == "drive") {
        s.value = param(slot, DistortionEffect::drive);
    } else if (key == "tone") {
        s.value = tone_to_hz(param(slot, DistortionEffect::tone));
    } else if (key == "type") {
        s.index = iparam(slot, DistortionEffect::type, 0, DistortionEffect::type_count - 1);
    } else if (key == "out") {
        s.value = param(slot, DistortionEffect::output);
    } else if (key == "autogain") {
        s.index = param(slot, DistortionEffect::auto_gain) >= 0.5f ? 1 : 0;
    } else if (key == "bits") {
        s.value = static_cast<float>(iparam(slot, BitcrusherEffect::bits, 1, 16));
    } else if (key == "down") {
        s.value = std::clamp(param(slot, BitcrusherEffect::downsample), 1.0f, 64.0f);
    } else if (key == "dither") {
        s.index = param(slot, BitcrusherEffect::dither) >= 0.5f ? 1 : 0;
    } else if (key == "mode") {
        s.index = iparam(slot, FilterEffect::mode, 0, FilterEffect::mode_count - 1);
    } else if (key == "cutoff") {
        s.value = param(slot, FilterEffect::cutoff);
    } else if (key == "reso") {
        s.value = param(slot, FilterEffect::reso);
    } else if (key == "slope") {
        s.index = iparam(slot, FilterEffect::slope, 0, FilterEffect::slope_count - 1);
    }
    return s;
}

TfxWrites track_fx_set_choice(const FxSlotStatus& slot, std::size_t ctl, int index)
{
    const auto key = key_of(slot.type, ctl);
    const float v = static_cast<float>(index);
    if (is_delay(slot)) { // issue #220
        const float on = index == 1 ? 1.0f : 0.0f;
        if (key == "ping") {
            return {{DelayEffect::ping_pong, on}};
        }
        if (key == "ratemode") {
            return {{DelayEffect::time_mode, on}};
        }
        if (key == "tail") {
            return {{DelayEffect::tail_on_stop, on}};
        }
        return {};
    }
    if (is_reverb(slot)) {
        const float on = index == 1 ? 1.0f : 0.0f;
        if (key == "freeze") {
            return {{ReverbEffect::freeze, on}};
        }
        if (key == "tail") {
            return {{ReverbEffect::tail_on_stop, on}};
        }
        return {};
    }
    if (engine::effect_has_key(slot.type)) { // issue #257, #336: the KEY's value, SELF 0, the engine track + 1, a GATE's DRY
        if (key == "key") {
            return {{engine::fx_key_param, static_cast<float>(engine::effect_key_source(slot.type, v))}};
        }
        return {};
    }
    if (key == "shape") {
        return {{TremoloEffect::shape, v}};
    }
    if (key == "ratemode") {
        return {{TremoloEffect::rate_mode, v}};
    }
    if (key == "launch") {
        return {{TremoloEffect::on_scene_launch, index == 0 ? 1.0f : 0.0f}};
    }
    if (key == "type") {
        return {{DistortionEffect::type, v}};
    }
    if (key == "autogain") {
        return {{DistortionEffect::auto_gain, v}};
    }
    if (key == "dither") {
        return {{BitcrusherEffect::dither, v}};
    }
    if (key == "mode") {
        return {{FilterEffect::mode, v}};
    }
    if (key == "slope") {
        return {{FilterEffect::slope, v}};
    }
    return {};
}

TfxWrites track_fx_set_value(const FxSlotStatus& slot, std::size_t ctl, float value)
{
    const auto key = key_of(slot.type, ctl);
    const auto spec = track_fx_ctl_value_spec(slot, ctl);
    const float v = std::clamp(value, spec.min, spec.max);
    if (key == "mix") {
        return {{mix_index, v / 100.0f}};
    }
    if (is_delay(slot)) { // issue #220
        if (key == "rate") {
            if (delay_free(slot)) {
                return {{DelayEffect::free_ms, v}};
            }
            return {{DelayEffect::rate, static_cast<float>(delay_rate_index(static_cast<int>(std::lround(v))))}};
        }
        if (key == "feedback") {
            return {{DelayEffect::feedback, v / 100.0f}};
        }
        if (key == "hp") {
            return {{DelayEffect::hp_hz, v}};
        }
        if (key == "lp") {
            return {{DelayEffect::lp_hz, v}};
        }
        return {};
    }
    if (is_reverb(slot)) {
        if (key == "size") {
            return {{ReverbEffect::size, v / 100.0f}};
        }
        if (key == "decay") {
            return {{ReverbEffect::decay, v}};
        }
        if (key == "pre") {
            return {{ReverbEffect::pre_delay, v}};
        }
        if (key == "damp") {
            return {{ReverbEffect::damp, v / 100.0f}};
        }
        if (key == "width") {
            return {{ReverbEffect::width, v / 100.0f}};
        }
        return {};
    }
    if (const auto p = lofi_param(slot, ctl)) {
        return {{*p, v / 100.0f}};
    }
    if (const auto p = eq_param(slot, ctl)) { // issue #228: in their units; the low cut's bottom is OFF
        return {{*p, *p == EqEffect::low_cut && v < eq_cut_snap_hz ? EqEffect::cut_off_hz : v}};
    }
    if (const auto p = comp_param(slot, ctl); p && *p != CompEffect::key) { // issue #257; KEY HPF's bottom is OFF
        return {{*p, *p == CompEffect::key_hpf && v < key_hpf_snap_hz ? CompEffect::hpf_off_hz : v}};
    }
    if (const auto p = gate_param(slot, ctl); p && *p != GateEffect::key) { // issue #336
        return {{*p, *p == GateEffect::key_hpf && v < key_hpf_snap_hz ? CompEffect::hpf_off_hz : v}};
    }
    if (const auto p = chop_param(slot, ctl)) { // issue #338: the choices by index
        const bool choice = *p == ChopEffect::rate || *p == ChopEffect::pattern;
        return {{*p, choice ? std::round(v) : *p == ChopEffect::smooth ? v : v / 100.0f}};
    }
    if (key == "rate") {
        if (track_fx_rate_mod(slot)) { // issue #305: the SYNC and FREE rates stay
            return {{rate_source_index, static_cast<float>(rate_source_at(v))}};
        }
        if (tremolo_free(slot)) {
            return {{TremoloEffect::free_hz, v}};
        }
        const auto rates = sync_rates_of(slot);
        const auto& r = rates[static_cast<std::size_t>(std::lround(v))];
        return {{TremoloEffect::division, static_cast<float>(r.division)}, {TremoloEffect::feel, static_cast<float>(r.feel)}};
    }
    if (key == "depth") {
        return {{TremoloEffect::depth, v / 100.0f}};
    }
    if (key == "phase") {
        return {{TremoloEffect::stereo_phase, v}};
    }
    if (key == "mix") {
        return {{mix_index, v / 100.0f}};
    }
    if (key == "drive") {
        return {{DistortionEffect::drive, v}};
    }
    if (key == "tone") {
        return {{DistortionEffect::tone, hz_to_tone(v)}};
    }
    if (key == "out") {
        return {{DistortionEffect::output, v}};
    }
    if (key == "bits") {
        return {{BitcrusherEffect::bits, std::round(v)}};
    }
    if (key == "down") {
        return {{BitcrusherEffect::downsample, v}};
    }
    if (key == "cutoff") {
        return {{FilterEffect::cutoff, v}};
    }
    if (key == "reso") {
        return {{FilterEffect::reso, v}};
    }
    return {};
}

TfxWrites track_fx_set_steps(const FxSlotStatus& slot, std::uint16_t steps)
{
    if (slot.type != EffectType::chop || steps == ChopEffect::steps_of(slot.params)) {
        return {};
    }
    TfxWrites out{{ChopEffect::steps, static_cast<float>(steps)}};
    if (ChopEffect::pattern_of(slot.params) != ChopEffect::pattern_user) {
        out.emplace_back(ChopEffect::pattern, static_cast<float>(ChopEffect::pattern_user)); // after the steps (ADR 0387)
    }
    return out;
}

std::string track_fx_summary(const FxSlotStatus& s, double sample_rate, const TrackList* row, std::size_t own_track,
                             ModSettingsSpan modulators)
{
    // Issue #305: on MOD the shape isn't in use.
    const auto shape_text = [&s](std::string_view name) {
        return track_fx_rate_mod(s) ? std::string() : std::string(dot) + std::string(name);
    };
    std::string text;
    switch (s.type) {
    case EffectType::tremolo:
        text = tremolo_rate_text(s, modulators) +
               shape_text(shape_names[static_cast<std::size_t>(iparam(s, TremoloEffect::shape, 0, 4))]) +
               std::string(dot) + percent(param(s, TremoloEffect::depth));
        break;
    case EffectType::autopan: // issue #215: "1/2 · SINE · 50%"
        text = tremolo_rate_text(s, modulators) +
               shape_text(pan_shape_names[static_cast<std::size_t>(iparam(s, AutopanEffect::shape, 0, AutopanEffect::shape_count - 1))]) +
               std::string(dot) + percent(std::clamp(param(s, AutopanEffect::depth), 0.0f, 1.0f));
        break;
    case EffectType::distortion:
        text = std::string(type_names[static_cast<std::size_t>(iparam(s, DistortionEffect::type, 0, 2))]) +
               std::string(dot) + signed_fixed(param(s, DistortionEffect::drive), 1) + " DB" + std::string(dot) +
               percent(s.mix);
        break;
    case EffectType::bitcrusher: {
        const int b = iparam(s, BitcrusherEffect::bits, 1, 16);
        text = (b < 10 ? "0" : "") + std::to_string(b) + " BIT" + std::string(dot) +
               crush_rate_text(param(s, BitcrusherEffect::downsample), sample_rate) + std::string(dot) + percent(s.mix);
        break;
    }
    case EffectType::filter:
        text = std::string(mode_names[static_cast<std::size_t>(iparam(s, FilterEffect::mode, 0, 3))]) +
               (iparam(s, FilterEffect::slope, 0, 1) == 1 ? " 24" : "") + std::string(dot) +
               hz_text(param(s, FilterEffect::cutoff)) + std::string(dot) + "RESO " + fixed(param(s, FilterEffect::reso), 2);
        break;
    case EffectType::lofi:
        text = "AGE " + percent(std::clamp(param(s, engine::LofiEffect::age), 0.0f, 1.0f)) + std::string(dot) +
               lofi_latency_text(sample_rate);
        break;
    case EffectType::delay: // issue #220: "1/8D · FB 35% · ST", "375 MS · FB 35% · PING"
        text = (delay_free(s) ? std::to_string(static_cast<int>(std::lround(delay_free_ms(s)))) + " MS"
                              : std::string(DelayEffect::rate_name(delay_rate_of(s)))) +
               std::string(dot) + "FB " + percent(delay_feedback(s)) + std::string(dot) +
               (switch_on(s, DelayEffect::ping_pong, false) ? "PING" : "ST");
        break;
    case EffectType::reverb: // issue #220: "2.0 S · PRE 10 MS", "FROZEN · ..."
        text = (switch_on(s, ReverbEffect::freeze, false) ? "FROZEN" + std::string(dot) : std::string()) +
               decay_text(reverb_decay(s)) + " S" + std::string(dot) + "PRE " +
               std::to_string(static_cast<int>(std::lround(reverb_pre(s)))) + " MS";
        break;
    case EffectType::eq: { // issue #228: "CUT 95HZ · L-3 M+4 H+3", the cut only when on
        const float cut = param(s, EqEffect::low_cut);
        text = (cut >= eq_cut_snap_hz ? "CUT " + eq_hz_text(cut) + std::string(dot) : std::string()) +
               eq_head_gain('L', param(s, EqEffect::low_gain)) + " " + eq_head_gain('M', param(s, EqEffect::mid_gain)) +
               " " + eq_head_gain('H', param(s, EqEffect::high_gain));
        break;
    }
    case EffectType::comp: { // issue #257: "4.0:1 · -18.0 DB · KEY T03", no KEY while SELF
        const int key = fx_key_shown(s, own_track); // its own track: SELF (ADR 0300)
        text = fixed(comp_value(s, CompEffect::ratio), 1) + ":1" + std::string(dot) +
               fixed(comp_value(s, CompEffect::thresh), 1) + " DB" +
               (key != CompEffect::key_self ? std::string(dot) + "KEY " + fx_key_label(key, row) : std::string());
        break;
    }
    case EffectType::gate: // issue #336: "-30.0 DB · KEY DRY", the KEY always (DRY by default, so SELF says something)
        text = fixed(gate_value(s, GateEffect::threshold), 1) + " DB" + std::string(dot) + "KEY " +
               fx_key_label(fx_key_shown(s, own_track), row);
        break;
    case EffectType::chop: { // issue #338: "1/16 · TRANCE", "1/8T · USER · 62%"
        const float depth = chop_value(s, ChopEffect::depth);
        text = std::string(ChopEffect::rate_name(ChopEffect::rate_of(s.params))) + std::string(dot) +
               ChopEffect::pattern_name(ChopEffect::pattern_of(s.params)) +
               (depth < 99.5f ? std::string(dot) + percent(depth / 100.0f) : std::string());
        break;
    }
    case EffectType::pass_through: text = "PASS THROUGH"; break;
    case EffectType::none: break;
    default: break;
    }
    return s.on ? text : "OFF" + std::string(dot) + text;
}

std::string eq_gain_text(float db)
{
    const float v = std::clamp(db == db ? db : 0.0f, -EqEffect::max_gain_db, EqEffect::max_gain_db);
    if (std::abs(v) < 0.05f) {
        return "0 DB";
    }
    return signed_fixed(v, 1) + " DB";
}

std::string eq_hz_text(float hz)
{
    return lofi_hz_text(std::max(hz == hz ? hz : 0.0f, 0.0f)); // "95HZ", "1.2K", "12.0K"
}

std::string eq_q_text(float q)
{
    const float v = std::clamp(q == q ? q : EqEffect::default_q, EqEffect::min_q, EqEffect::max_q);
    return "Q " + fixed(v, v >= 9.95f ? 0 : 1); // "Q 0.7", "Q 10"
}

std::string eq_cut_text(float hz)
{
    return !(hz >= eq_cut_snap_hz) ? std::string("OFF") : eq_hz_text(hz);
}

std::string lofi_band_text(bool low_pass, float value)
{
    const float v = std::clamp(value == value ? value : 0.0f, 0.0f, 1.0f);
    if (v <= 0.0f) {
        return "OPEN";
    }
    return lofi_hz_text(low_pass ? engine::LofiEffect::low_pass_hz(v) : engine::LofiEffect::high_pass_hz(v));
}

std::string lofi_latency_text(double sample_rate)
{
    const double rate = sample_rate > 0.0 ? sample_rate : 48000.0;
    const double ms = 1000.0 * static_cast<double>(engine::LofiEffect::latency_frames(rate)) / rate;
    return std::to_string(static_cast<int>(std::lround(ms))) + " MS LATE";
}

TrackFxSlotLook track_fx_slot_look(std::size_t slot, const FxSlotStatus& status, bool bypass,
                                   const std::array<float, 2>& peak, double sample_rate, float gr_db,
                                   const TrackList* row, std::size_t own_track, ModSettingsSpan modulators,
                                   bool gate_open, const ChopView* chop)
{
    TrackFxSlotLook l;
    if (status.type == EffectType::none) {
        return l;
    }
    l.empty = false;
    l.name = (slot < 9 ? "0" : "") + std::to_string(slot + 1) + " " + track_fx_name(status.type);
    l.summary = track_fx_summary(status, sample_rate, row, own_track, modulators);
    l.on = status.on;
    l.bypassed = bypass;
    l.meter = segment_meter(std::max(peak[0], peak[1]));
    if (track_fx_dynamics(status.type)) { // issue #257: the GR on the head, live (0 while OFF)
        l.gr = true;
        l.gr_tenths = status.on ? static_cast<int>(std::lround(std::clamp(gr_db == gr_db ? gr_db : 0.0f, 0.0f, 99.9f) * 10.0f)) : 0;
    }
    if (is_gate(status)) { // issue #336
        l.gate = !status.on || bypass ? GateLight::off : gate_open ? GateLight::open : GateLight::closed;
        const float range = -gate_value(status, GateEffect::range);
        l.gate_fill = range > 0.0f ? std::clamp(static_cast<float>(l.gr_tenths) / 10.0f / range, 0.0f, 1.0f) : 0.0f;
    }
    if (chop != nullptr && status.type == EffectType::chop) { // issue #338
        l.chop = *chop;
        if (bypass) {
            l.chop->step = -1; // the sound passes it by
        }
    }
    return l;
}

std::string gate_light_text(GateLight light)
{
    switch (light) {
    case GateLight::open: return "OPEN";
    case GateLight::closed: return "CLOSED";
    case GateLight::off: return "OFF";
    case GateLight::none: break;
    }
    return {};
}

// ---------------------------------------------------------------------------
// Pictures

double delay_time_ms(const FxSlotStatus& s, double tempo_bpm) noexcept
{
    if (!is_delay(s)) {
        return 0.0;
    }
    engine::EffectParams p = engine::default_effect_params(EffectType::delay);
    for (std::size_t i = 0; i < p.values.size(); ++i) {
        if (s.params.values[i] == s.params.values[i]) {
            p.values[i] = s.params.values[i];
        }
    }
    return DelayEffect::time_ms(p, tempo_bpm);
}

float log_axis_x(double hz) noexcept
{
    const double f = std::clamp(hz == hz ? hz : 20.0, 20.0, 20000.0);
    return static_cast<float>(std::log10(f / 20.0) / 3.0);
}

double log_axis_hz(float x) noexcept
{
    return 20.0 * std::pow(1000.0, static_cast<double>(std::clamp(x == x ? x : 0.0f, 0.0f, 1.0f)));
}

FxPicture track_fx_picture(const FxSlotStatus& s, std::size_t points, double tempo_bpm, double sample_rate,
                           ModSettingsSpan modulators, std::uint32_t beats_per_bar)
{
    FxPicture p;
    points = std::max<std::size_t>(points, 2);
    p.a.resize(points);
    p.b.resize(points);
    const auto x_at = [&](std::size_t i) { return static_cast<double>(i) / static_cast<double>(points - 1); };
    switch (s.type) {
    case EffectType::tremolo: {
        const float depth = std::clamp(param(s, TremoloEffect::depth), 0.0f, 1.0f);
        if (track_fx_rate_mod(s)) { // issue #305: the source's trace, live; both sides the same
            const std::size_t m = s.rate_source;
            p.b.clear();
            p.guides = {1.0f - depth};
            p.reach = depth;
            p.mod_trace = m < modulators.size() && modulators[m].type != engine::ModType::none && modulators[m].on;
            if (p.mod_trace) {
                p.a.clear();
            } else {
                std::fill(p.a.begin(), p.a.end(), 1.0f); // no movement: full level
            }
            p.caption = "GAIN" + std::string(dot) + rate_source_text(m, modulators);
            break;
        }
        const int shape = iparam(s, TremoloEffect::shape, 0, TremoloEffect::shape_count - 1);
        const double lead = std::clamp(param(s, TremoloEffect::stereo_phase), 0.0f, 180.0f) / 360.0;
        for (std::size_t i = 0; i < points; ++i) {
            const double ph = 2.0 * x_at(i); // two cycles
            const auto at = [&](double phase) {
                return 1.0f - depth * (1.0f - TremoloEffect::level(shape, phase - std::floor(phase)));
            };
            p.a[i] = at(ph);
            p.b[i] = at(ph + lead);
        }
        p.caption = "GAIN" + std::string(dot) + "L SOLID" + std::string(dot) + "R DASHED";
        break;
    }
    case EffectType::distortion: {
        const int type = iparam(s, DistortionEffect::type, 0, DistortionEffect::type_count - 1);
        const float g = std::pow(10.0f, std::clamp(param(s, DistortionEffect::drive), 0.0f, 48.0f) / 20.0f);
        const float mix = std::clamp(s.mix, 0.0f, 1.0f);
        for (std::size_t i = 0; i < points; ++i) {
            const auto x = static_cast<float>(-1.0 + 2.0 * x_at(i));
            const float y = mix * DistortionEffect::shape(type, x * g) + (1.0f - mix) * x;
            p.a[i] = std::clamp(0.5f + 0.5f * y, 0.0f, 1.0f);
            p.b[i] = 0.5f + 0.5f * x;
        }
        p.caption = "IN > OUT" + std::string(dot) + std::string(type_names[static_cast<std::size_t>(type)]) +
                    std::string(dot) + "DASHED CLEAN";
        break;
    }
    case EffectType::bitcrusher: {
        const int bits = iparam(s, BitcrusherEffect::bits, 1, 16);
        const double factor = std::clamp(static_cast<double>(param(s, BitcrusherEffect::downsample)), 1.0, 64.0);
        constexpr double period = 96.0; // frames in the cycle drawn
        for (std::size_t i = 0; i < points; ++i) {
            const double frame = x_at(i) * period;
            const double held = std::floor(frame / factor) * factor;
            const auto in = static_cast<float>(0.9 * std::sin(2.0 * std::numbers::pi * held / period));
            const float q = BitcrusherEffect::quantize(in, bits);
            p.a[i] = std::clamp(0.5f + 0.5f * q, 0.0f, 1.0f);
            p.b[i] = static_cast<float>(0.5 + 0.45 * std::sin(2.0 * std::numbers::pi * frame / period));
        }
        p.caption = std::string(bits < 10 ? "0" : "") + std::to_string(bits) + " BIT" + std::string(dot) + "HOLD " +
                    fixed(factor, 1) + std::string(dot) + "DASHED IN";
        break;
    }
    case EffectType::filter: {
        const int mode = iparam(s, FilterEffect::mode, 0, FilterEffect::mode_count - 1);
        const int slope = iparam(s, FilterEffect::slope, 0, FilterEffect::slope_count - 1);
        const double reso = std::clamp(static_cast<double>(param(s, FilterEffect::reso)), 0.0, 1.0);
        const double fc = std::clamp(static_cast<double>(param(s, FilterEffect::cutoff)), 20.0, 20000.0);
        const double k1 = FilterEffect::stage1_k(mode, slope, reso);
        const double k2 = FilterEffect::stage2_k(mode, slope, reso);
        const auto stage = [mode](std::complex<double> sj, double k) {
            const auto den = sj * sj + k * sj + 1.0;
            switch (mode) {
            case FilterEffect::high_pass: return sj * sj / den;
            case FilterEffect::band_pass: return k * sj / den;
            case FilterEffect::notch: return (sj * sj + 1.0) / den;
            default: return std::complex<double>(1.0) / den;
            }
        };
        for (std::size_t i = 0; i < points; ++i) {
            const double f = 20.0 * std::pow(1000.0, x_at(i));
            const std::complex<double> sj(0.0, f / fc);
            auto h = stage(sj, k1);
            if (slope == FilterEffect::db24) {
                h *= stage(sj, k2);
            }
            const double db = std::clamp(20.0 * std::log10(std::max(std::abs(h), 1.0e-9)), -36.0, 12.0);
            p.a[i] = static_cast<float>((db + 36.0) / 48.0);
            p.b[i] = 36.0f / 48.0f;
        }
        p.caption = std::string(mode_names[static_cast<std::size_t>(mode)]) + std::string(dot) + hz_text(fc) +
                    std::string(dot) + "DASHED 0 DB";
        break;
    }
    case EffectType::lofi: {
        // The band with AGE added: 12 dB Butterworth LP and HP, each faded in
        // from the plain signal over its knob's first 5% (as the engine).
        using L = engine::LofiEffect;
        const float age = std::clamp(param(s, L::age), 0.0f, 1.0f);
        const float lp = L::effective(L::low_pass, std::clamp(param(s, L::low_pass), 0.0f, 1.0f), age);
        const float hp = L::effective(L::high_pass, std::clamp(param(s, L::high_pass), 0.0f, 1.0f), age);
        const double lp_hz = L::low_pass_hz(lp);
        const double hp_hz = L::high_pass_hz(hp);
        const double lp_open = L::band_open(lp);
        const double hp_open = L::band_open(hp);
        for (std::size_t i = 0; i < points; ++i) {
            const double f = 20.0 * std::pow(1000.0, x_at(i));
            const std::complex<double> sl(0.0, f / lp_hz);
            const std::complex<double> sh(0.0, f / hp_hz);
            const auto low = 1.0 / (sl * sl + std::numbers::sqrt2 * sl + 1.0);
            const auto high = sh * sh / (sh * sh + std::numbers::sqrt2 * sh + 1.0);
            const auto h = (lp_open + (1.0 - lp_open) * low) * (hp_open + (1.0 - hp_open) * high);
            const double db = std::clamp(20.0 * std::log10(std::max(std::abs(h), 1.0e-9)), -36.0, 12.0);
            p.a[i] = static_cast<float>((db + 36.0) / 48.0);
            p.b[i] = 36.0f / 48.0f;
        }
        p.caption = "LO-FI" + std::string(dot) + lofi_latency_text(48000.0);
        break;
    }
    case EffectType::autopan: {
        // Issue #215: the left-right line and how far it swings; the dot is live.
        p.a.clear();
        p.b.clear();
        p.pan_line = true;
        p.reach = std::clamp(param(s, AutopanEffect::depth), 0.0f, 1.0f);
        const int pct = static_cast<int>(std::lround(p.reach * 100.0f));
        p.caption = (track_fx_rate_mod(s) ? rate_source_text(s.rate_source, modulators) : std::string("PAN")) +
                    std::string(dot) +
                    (pct == 0 ? std::string("C") : "L" + std::to_string(pct) + " TO R" + std::to_string(pct));
        break;
    }
    case EffectType::delay: {
        // Issue #220: 8 repeats, the first at 1, each next Feedback times the
        // last (the repeats' own level; the slot's Mix scales them all).
        p.a.clear();
        p.b.clear();
        const float fb = delay_feedback(s);
        constexpr std::size_t taps = 8;
        p.taps.resize(taps);
        float level = 1.0f;
        for (std::size_t i = 0; i < taps; ++i) {
            p.taps[i] = level;
            level *= fb;
        }
        p.taps_ping = switch_on(s, DelayEffect::ping_pong, false);
        const int ms = static_cast<int>(std::lround(delay_time_ms(s, tempo_bpm)));
        p.caption = "TAPS " + std::to_string(ms) + " MS APART" + std::string(dot) + "FB " + percent(fb) +
                    (p.taps_ping ? std::string(dot) + "R DASHED" : std::string());
        break;
    }
    case EffectType::reverb: {
        // Issue #220: the level in dB (0 at the top, -60 at the bottom) over
        // the time: silent until Pre, then -60 dB over Decay; the top end
        // falls over Decay x (1 - 0.95 Damp) (0091: RT60 at Nyquist).
        p.a.clear();
        p.b.clear();
        const double pre = static_cast<double>(reverb_pre(s)) / 1000.0;
        const double decay = static_cast<double>(reverb_decay(s));
        const double damp = static_cast<double>(reverb_unit(s, ReverbEffect::damp, 0.4f));
        const double span = std::max(pre + decay * 1.2, 0.4);
        const auto x = [&](double t) { return static_cast<float>(std::clamp(t / span, 0.0, 1.0)); };
        const auto y = [](double db) { return static_cast<float>(std::clamp(1.0 + db / 60.0, 0.0, 1.0)); };
        p.guides = {y(-20.0), y(-40.0)};
        if (switch_on(s, ReverbEffect::freeze, false)) {
            p.solid = {{0.0f, 0.0f}, {x(pre), 0.0f}, {x(pre), y(-4.0)}, {1.0f, y(-4.0)}};
            p.caption = "FROZEN" + std::string(dot) + "THE TAIL HOLDS";
        } else {
            p.solid = {{0.0f, 0.0f}, {x(pre), 0.0f}, {x(pre), 1.0f}, {x(pre + decay), 0.0f}, {1.0f, 0.0f}};
            p.dashed = {{x(pre), 1.0f}, {x(pre + decay * (1.0 - 0.95 * damp)), 0.0f}};
            p.caption = "-60 DB IN " + decay_text(static_cast<float>(decay)) + " S" + std::string(dot) + "TOP END DASHED";
        }
        break;
    }
    case EffectType::eq: {
        // Issue #228 (ADR 0255): the settled response at +-18 dB on the log
        // axis, 0 dB dashed through the middle, a dot at each band.
        const double rate = sample_rate > 0.0 ? sample_rate : 48000.0;
        const float mix = std::clamp(s.mix, 0.0f, 1.0f);
        const auto y_of = [](double db) {
            return static_cast<float>(std::clamp(0.5 + db / (2.0 * EqEffect::max_gain_db), 0.0, 1.0));
        };
        const auto db_at = [&](double hz) { return EqEffect::response_db(s.params, hz, rate, mix); };
        for (std::size_t i = 0; i < points; ++i) {
            p.a[i] = y_of(db_at(log_axis_hz(static_cast<float>(x_at(i)))));
            p.b[i] = 0.5f;
        }
        p.log_axis = true;
        p.grid_x = {log_axis_x(100.0), log_axis_x(1000.0), log_axis_x(10000.0)};
        for (const auto& [f, lo, hi] : {std::array<float, 3>{param(s, EqEffect::low_freq), EqEffect::min_low_hz, EqEffect::max_low_hz},
                                       std::array<float, 3>{param(s, EqEffect::mid_freq), EqEffect::min_mid_hz, EqEffect::max_mid_hz},
                                       std::array<float, 3>{param(s, EqEffect::high_freq), EqEffect::min_high_hz, EqEffect::max_high_hz}}) {
            const double hz = std::clamp(static_cast<double>(f), static_cast<double>(lo), static_cast<double>(hi));
            p.dots.push_back({log_axis_x(hz), y_of(db_at(hz))});
        }
        p.caption = "RESPONSE ±" "18 DB";
        break;
    }
    case EffectType::comp: {
        // Issue #257: the channel COMP's curve (comp_picture's -60..+12 dB
        // out over -60..0 in) with the slot's Makeup, and its Mix: the dry
        // input blended in below 100% (parallel compression).
        const float t = comp_value(s, CompEffect::thresh);
        const float r = comp_value(s, CompEffect::ratio);
        const float knee = comp_value(s, CompEffect::knee);
        const float makeup = comp_value(s, CompEffect::makeup);
        const float mix = std::clamp(s.mix, 0.0f, 1.0f);
        for (std::size_t i = 0; i < points; ++i) {
            const float in = -60.0f + 60.0f * static_cast<float>(i) / static_cast<float>(points - 1);
            const float wet = std::pow(10.0f, (makeup - engine::comp_gain_reduction_db(in, t, r, knee)) / 20.0f);
            const float out = in + 20.0f * std::log10(std::max(mix * wet + (1.0f - mix), 1.0e-6f));
            p.a[i] = std::clamp((out + 60.0f) / 72.0f, 0.0f, 1.0f);
            p.b[i] = (in + 60.0f) / 72.0f;
        }
        p.caption = "IN > OUT" + std::string(dot) + "KNEE " + fixed(knee, 1) + " DB" +
                    (mix < 0.995f ? std::string(dot) + "MIX " + percent(mix) : std::string());
        break;
    }
    case EffectType::gate: {
        // Issue #336: the gain over time round one hit, ATTACK, HOLD (from
        // the detector's 10 ms on), RELEASE, a little closed before and
        // after; the y axis -80..0 dB. ATTACK is linear in gain, RELEASE in
        // dB, as GateEffect's; the Mix blends the dry in.
        p.a.clear();
        p.b.clear();
        const float range = gate_value(s, GateEffect::range);
        const float attack = gate_value(s, GateEffect::attack);
        const float hold = gate_value(s, GateEffect::hold) + static_cast<float>(GateEffect::detector_ms);
        const float release = gate_value(s, GateEffect::release);
        const float mix = std::clamp(s.mix, 0.0f, 1.0f);
        const float total = attack + hold + release;
        constexpr float lead = 0.08f; // closed, each side
        const auto add = [&](float ms, float gain) {
            const float db = 20.0f * std::log10(std::max(mix * gain + 1.0f - mix, 1.0e-6f));
            p.solid.push_back({lead + (1.0f - 2.0f * lead) * ms / total,
                               std::clamp(1.0f - db / GateEffect::min_db, 0.0f, 1.0f)});
        };
        const float closed = std::pow(10.0f, range / 20.0f);
        add(0.0f, closed);
        p.solid.front()[0] = 0.0f;
        constexpr int steps = 16;
        for (int i = 0; i <= steps; ++i) {
            const float x = static_cast<float>(i) / static_cast<float>(steps);
            add(attack * x, closed + (1.0f - closed) * x);
        }
        for (int i = 0; i <= steps; ++i) {
            const float x = static_cast<float>(i) / static_cast<float>(steps);
            add(attack + hold + release * x, std::pow(10.0f, range * x / 20.0f));
        }
        p.solid.push_back({1.0f, p.solid.back()[1]});
        p.guides = {0.25f, 0.5f, 0.75f}; // -60, -40, -20 dB
        p.caption = "GAIN" + std::string(dot) + "SHUT " + std::to_string(static_cast<int>(std::lround(hold + release))) +
                    " MS AFTER";
        break;
    }
    case EffectType::chop: {
        // Issue #338: the gain over the pattern's loop, as ChopEffect places
        // its steps: an edge starts on its step and takes SMOOTH, or the
        // whole step when that is shorter, along a smoothstep.
        p.a.clear();
        p.b.clear();
        const int rate = ChopEffect::rate_of(s.params);
        const auto steps = ChopEffect::steps_of(s.params);
        const int loop = ChopEffect::loop_steps(rate, beats_per_bar);
        const double step_beats = ChopEffect::rate_beats(rate);
        const double loop_beats = static_cast<double>(loop) * step_beats;
        const double swing = static_cast<double>(chop_value(s, ChopEffect::swing)) / 100.0;
        const double smooth = static_cast<double>(chop_value(s, ChopEffect::smooth)) / 60000.0 * std::max(tempo_bpm, 1.0); // beats
        const float closed = 1.0f - std::clamp(s.mix, 0.0f, 1.0f) * chop_value(s, ChopEffect::depth) / 100.0f;
        const auto gain = [&](int step) {
            return (steps >> (step % ChopEffect::step_count) & 1) != 0 ? 1.0f : closed;
        };
        const auto begin = [&](int step) {
            return (static_cast<double>(step) + (step % 2 == 1 ? swing : 0.0)) * step_beats;
        };
        const auto add = [&](double beat, float y) { p.solid.push_back({static_cast<float>(beat / loop_beats), y}); };
        float from = gain(loop - 1);
        for (int k = 0; k < loop; ++k) {
            const double end = k + 1 < loop ? begin(k + 1) : loop_beats;
            const float to = gain(k);
            if (to != from) {
                const double edge = std::min(smooth, end - begin(k));
                constexpr int parts = 6;
                for (int i = 0; i <= parts; ++i) {
                    const float x = static_cast<float>(i) / static_cast<float>(parts);
                    add(begin(k) + edge * static_cast<double>(x), from + (to - from) * x * x * (3.0f - 2.0f * x));
                }
            } else {
                add(begin(k), to);
            }
            add(end, to);
            from = to;
        }
        for (int beat = 1; static_cast<double>(beat) < loop_beats - 1.0e-6; ++beat) {
            p.grid_x.push_back(static_cast<float>(static_cast<double>(beat) / loop_beats));
        }
        const int bars = std::max(1, static_cast<int>(std::lround(loop_beats / static_cast<double>(std::max(beats_per_bar, 1u)))));
        p.caption = "GAIN" + std::string(dot) + std::to_string(bars) + (bars == 1 ? " BAR" : " BARS");
        break;
    }
    default: p.a.clear(); p.b.clear(); break;
    }
    return p;
}

float autopan_position(const FxSlotStatus& s, double grid_beat, double free_cycles, std::uint64_t seed,
                       std::optional<float> source) noexcept
{
    if (s.type != EffectType::autopan) {
        return 0.0f;
    }
    const float depth = std::clamp(param(s, AutopanEffect::depth), 0.0f, 1.0f);
    if (track_fx_rate_mod(s)) { // issue #305
        return source ? depth * (2.0f * std::clamp(*source, 0.0f, 1.0f) - 1.0f) : 0.0f;
    }
    const double phase = static_cast<double>(std::clamp(param(s, AutopanEffect::phase), 0.0f, AutopanEffect::max_phase_degrees)) / 360.0;
    // As AutopanEffect::process: the cycle's position (unwrapped, RANDOM counts the cycles).
    const double at = tremolo_free(s) ? free_cycles + phase
                                      : grid_beat / AutopanEffect::cycle_beats(division_of(s), feel_of(s)) + phase;
    const int shape = iparam(s, AutopanEffect::shape, 0, AutopanEffect::shape_count - 1);
    const float v = shape == AutopanEffect::random ? AutopanEffect::random_position(seed, at)
                                                   : AutopanEffect::shape_value(shape, at);
    return std::clamp(depth * v, -1.0f, 1.0f);
}

std::uint64_t track_fx_seed(std::size_t track, std::size_t slot) noexcept
{
    // FxChain::make_unit_locked (issue #192), the chain seeded by its track (Engine).
    std::uint64_t z = static_cast<std::uint64_t>(track) * 0x9E3779B97F4A7C15ull + static_cast<std::uint64_t>(slot) + 1u;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return z;
}

double autopan_free_hz(const FxSlotStatus& s) noexcept
{
    if (s.type != EffectType::autopan || !tremolo_free(s)) {
        return 0.0;
    }
    return static_cast<double>(std::clamp(param(s, AutopanEffect::free_hz), AutopanEffect::min_hz, AutopanEffect::max_hz));
}

FxPicture comp_picture(const engine::TrackCompressorStatus& comp, std::size_t points)
{
    FxPicture p;
    points = std::max<std::size_t>(points, 2);
    p.a.resize(points);
    p.b.resize(points);
    const float t = comp.params[static_cast<std::size_t>(CompParam::threshold)];
    const float r = comp.params[static_cast<std::size_t>(CompParam::ratio)];
    const float knee = comp.params[static_cast<std::size_t>(CompParam::knee)];
    for (std::size_t i = 0; i < points; ++i) {
        const float in = -60.0f + 60.0f * static_cast<float>(i) / static_cast<float>(points - 1);
        const float out = in - engine::comp_gain_reduction_db(in, t, r, knee) + comp.makeup_applied_db;
        p.a[i] = std::clamp((out + 60.0f) / 72.0f, 0.0f, 1.0f); // -60..+12 dB
        p.b[i] = (in + 60.0f) / 72.0f;
    }
    p.caption = "IN > OUT" + std::string(dot) + "KNEE " + fixed(knee, 1) + " DB";
    return p;
}

// ---------------------------------------------------------------------------
// The channel end

ValueSpec end_ctl_value_spec(EndCtl ctl)
{
    switch (ctl) {
    case EndCtl::comp_thresh: return ValueSpec{-60.0f, 0.0f, -18.0f, 1, Curve::linear, ""};
    case EndCtl::comp_ratio: return ValueSpec{1.0f, 20.0f, 4.0f, 1, Curve::exponential, ":1"};
    case EndCtl::comp_makeup: return ValueSpec{0.0f, 24.0f, 0.0f, 1, Curve::linear, ""};
    case EndCtl::comp_attack: return ValueSpec{0.1f, 100.0f, 10.0f, 1, Curve::exponential, "MS"};
    case EndCtl::comp_release: return ValueSpec{5.0f, 2000.0f, 100.0f, 0, Curve::exponential, "MS"};
    case EndCtl::comp_knee: return ValueSpec{0.0f, 24.0f, 6.0f, 1, Curve::linear, ""};
    case EndCtl::level: return ValueSpec{-60.0f, 6.0f, 0.0f, 1, Curve::linear, ""};
    case EndCtl::pan: return ValueSpec{-100.0f, 100.0f, 0.0f, 0, Curve::linear, "", true};
    case EndCtl::count: break;
    }
    return ValueSpec{};
}

float end_ctl_value(EndCtl ctl, const engine::TrackCompressorStatus& comp, float level_db, float pan) noexcept
{
    const auto p = [&](engine::CompParam c) { return comp.params[static_cast<std::size_t>(c)]; };
    switch (ctl) {
    case EndCtl::comp_thresh: return p(engine::CompParam::threshold);
    case EndCtl::comp_ratio: return p(engine::CompParam::ratio);
    case EndCtl::comp_makeup: return comp.auto_makeup ? comp.makeup_applied_db : p(engine::CompParam::makeup);
    case EndCtl::comp_attack: return p(engine::CompParam::attack);
    case EndCtl::comp_release: return p(engine::CompParam::release);
    case EndCtl::comp_knee: return p(engine::CompParam::knee);
    case EndCtl::level: return db_knob(level_db);
    case EndCtl::pan: return pan * 100.0f;
    case EndCtl::count: break;
    }
    return 0.0f;
}

std::string_view end_ctl_label(EndCtl ctl, bool compact)
{
    if (compact) {
        switch (ctl) {
        case EndCtl::comp_thresh: return "Thr";
        case EndCtl::comp_makeup: return "Make";
        case EndCtl::comp_attack: return "Atk";
        case EndCtl::comp_release: return "Rel";
        default: break;
        }
    }
    switch (ctl) {
    case EndCtl::comp_thresh: return "Thresh";
    case EndCtl::comp_ratio: return "Ratio";
    case EndCtl::comp_makeup: return "Makeup";
    case EndCtl::comp_attack: return "Attack";
    case EndCtl::comp_release: return "Release";
    case EndCtl::comp_knee: return "Knee";
    case EndCtl::level: return "Level";
    case EndCtl::pan: return "Pan";
    case EndCtl::count: break;
    }
    return "";
}

float knob_db(float value) noexcept
{
    return value <= -60.0f ? -std::numeric_limits<float>::infinity() : value;
}

float db_knob(float db) noexcept
{
    return db <= -60.0f || !(db == db) ? -60.0f : std::min(db, 6.0f);
}

std::optional<std::string> end_ctl_value_text(EndCtl ctl, float value)
{
    switch (ctl) {
    case EndCtl::level: return value <= -60.0f ? std::string("-INF") : signed_fixed(value, 1);
    case EndCtl::pan: {
        const int p = static_cast<int>(std::lround(value));
        return p == 0 ? std::string("C") : (p < 0 ? "L" : "R") + std::to_string(std::abs(p));
    }
    case EndCtl::comp_attack: return value < 10.0f ? fixed(value, 1) + "MS" : fixed(value, 0) + "MS";
    case EndCtl::comp_release: return value >= 1000.0f ? fixed(value / 1000.0f, 2) + "S" : fixed(value, 0) + "MS";
    case EndCtl::comp_makeup: return signed_fixed(value, 1);
    default: break;
    }
    return std::nullopt;
}

CompParam comp_param_of(EndCtl ctl) noexcept
{
    switch (ctl) {
    case EndCtl::comp_ratio: return CompParam::ratio;
    case EndCtl::comp_makeup: return CompParam::makeup;
    case EndCtl::comp_attack: return CompParam::attack;
    case EndCtl::comp_release: return CompParam::release;
    case EndCtl::comp_knee: return CompParam::knee;
    default: break;
    }
    return CompParam::threshold;
}

std::string comp_summary(const engine::TrackCompressorStatus& comp)
{
    const auto text = fixed(comp.params[static_cast<std::size_t>(CompParam::ratio)], 1) + ":1" + std::string(dot) +
                      fixed(comp.params[static_cast<std::size_t>(CompParam::threshold)], 1) + " DB";
    return comp.on ? text : "OFF" + std::string(dot) + text;
}

// ---------------------------------------------------------------------------
// Layout

TrackFxSlotLayout layout_track_fx_slot(Rect slot, EffectType type, BottomHeight height)
{
    using namespace track_fx;
    TrackFxSlotLayout l;
    l.slot = slot;
    const auto specs = track_fx_controls(type);
    l.controls.assign(specs.size(), Rect{});
    const bool folded = height == BottomHeight::folded;
    const int head = std::min(head_h, slot.h);
    l.on = Rect{slot.x, slot.y, std::min(44, slot.w), head};
    l.head = Rect{slot.x + 48, slot.y, std::max(0, slot.w - 48), head};
    if (folded || type == EffectType::none) {
        return l;
    }
    // The controls: rows of tiles at least 44 px wide, as tall as fits (to
    // 112), in as many rows as the area holds (2). Those that don't fit
    // (LO-FI's last ones in a narrow slot, issue #193) join the second-level
    // row at 400. A big tile (LO-FI's AGE) takes both rows of the first
    // column when every tile still fits.
    const auto main = track_fx_main_count(type);
    // GATE (issue #336): its light and reduction over the tiles, which are 18 px shorter for it.
    // CHOP (issue #338): its 16 steps there, the tiles in one row under them.
    const bool is_chop = type == EffectType::chop;
    const int steps_h = height == BottomHeight::grown ? chop_h_grown : chop_h;
    const int light = type == EffectType::gate ? gate_h + 4 : is_chop ? steps_h + 4 : 0;
    const int area_y = slot.y + head_h + 4 + light;
    const int area_h = is_chop ? label_h + 44 : 2 * (label_h + 44) + 4 + 36 - light; // 164: the 220 px tab's
    if (is_chop) {
        l.steps = Rect{slot.x, slot.y + head_h + 4, slot.w, steps_h};
    } else if (light > 0) {
        l.gate = Rect{slot.x, slot.y + head_h + 4, slot.w, gate_h};
    }
    const int max_rows = (area_h + 4) / (label_h + tile_min + 4);
    const int n = static_cast<int>(main);
    std::vector<std::size_t> spilled;
    if (n > 0) {
        // DELAY and REVERB (issue #220, ADR 0248): one 3 x 2 at every width,
        // the tiles across the slot.
        const int grid = track_fx_grid_columns(type);
        const int cols = std::clamp(grid > 0 ? std::min(grid, (slot.w + 4) / 48) : (slot.w + 4) / 48, 1, n);
        const int g = cols > 1 ? std::min(slot_gap, (slot.w - cols * 44) / (cols - 1)) : 0;
        const int fill = (slot.w - (cols - 1) * g) / cols;
        const int tw = grid > 0 ? std::min(118, fill) : std::min(tile_w_max, fill); // no slabs: 3 controls stay tiles
        const bool has_big = std::any_of(specs.begin(), specs.end(), [](const TfxCtlSpec& s) { return s.big && !s.second; });
        const bool big = has_big && max_rows >= 2 && cols >= 2 && n + 1 <= 2 * cols;
        // Issue #307: Rate Mode at 220, in the cell after the main tiles.
        const auto also = height == BottomHeight::normal
                              ? std::find_if(specs.begin(), specs.end(), [](const TfxCtlSpec& s) { return s.also_220; })
                              : specs.end();
        const int cells = n + (big ? 1 : 0) + (also != specs.end() ? 1 : 0);
        const int rows = std::min(max_rows, (cells + cols - 1) / cols);
        const int row_h = std::max(label_h + tile_min, std::min(label_h + tile_max, (area_h - (rows - 1) * 4) / rows));
        int k = 0; // the next cell, row by row
        for (std::size_t i = 0; i < specs.size(); ++i) {
            if (specs[i].second) {
                continue;
            }
            if (big && specs[i].big) {
                l.controls[i] = Rect{slot.x, area_y, tw, 2 * row_h + 4};
                continue;
            }
            if (big && k % cols == 0) {
                ++k; // the big tile's column
            }
            if (k >= rows * cols) {
                spilled.push_back(i);
                continue;
            }
            const int r = k / cols;
            const int c = k % cols;
            l.controls[i] = Rect{slot.x + c * (tw + g), area_y + r * (row_h + 4), tw, row_h};
            ++k;
        }
        if (also != specs.end() && k < rows * cols) {
            const int c = k % cols;
            // Alone in its row (a 256 px slot): as wide as at 400.
            const int w = c == 0 ? std::min(118, slot.w) : tw;
            l.controls[static_cast<std::size_t>(also - specs.begin())] =
                Rect{slot.x + c * (tw + g), area_y + (k / cols) * (row_h + 4), w, row_h};
        }
    }
    if (height == BottomHeight::grown) {
        // What didn't fit, the second-level settings and the live picture under them.
        const int y2 = area_y + area_h + 4;
        std::vector<std::size_t> row2 = spilled;
        for (std::size_t i = 0; i < specs.size(); ++i) {
            if (specs[i].second) {
                row2.push_back(i);
            }
        }
        const int n2 = std::max(2, static_cast<int>(row2.size()));
        const int g2 = std::clamp((slot.w - n2 * 44) / (n2 - 1), 0, slot_gap);
        const int w2 = std::min(118, (slot.w - (n2 - 1) * g2) / n2);
        for (std::size_t k = 0; k < row2.size(); ++k) {
            const int x = slot.x + static_cast<int>(k) * (w2 + g2);
            if (w2 >= 44 && x + w2 <= slot.right()) {
                l.controls[row2[k]] = Rect{x, y2, w2, label_h + 44};
            }
        }
        const int py = y2 + label_h + 44 + 8;
        l.picture = Rect{slot.x, py, slot.w, std::max(0, slot.bottom() - py)};
    }
    return l;
}

std::vector<std::size_t> track_fx_knob_controls(int width, BottomHeight height, std::size_t slot, EffectType type)
{
    std::vector<std::size_t> out;
    if (slot >= track_fx_slots || type == EffectType::none) {
        return out;
    }
    const auto h = height == BottomHeight::folded ? BottomHeight::normal : height;
    const auto tab = layout_track_fx(width, h, slot / 4);
    const auto l = layout_track_fx_slot(tab.slots[slot], type, h);
    const auto specs = track_fx_controls(type);
    for (std::size_t i = 0; i < specs.size() && i < l.controls.size(); ++i) {
        if (specs[i].second && h != BottomHeight::grown) {
            continue; // issue #307: 220's Rate Mode takes no panel knob
        }
        if (!l.controls[i].empty()) {
            out.push_back(i); // tiles and choices (issue #239, ADR 0279)
        }
    }
    // Reading order: top row left to right, then the next (a big tile, two
    // rows tall in the first column, first).
    std::stable_sort(out.begin(), out.end(), [&](std::size_t a, std::size_t b) {
        const auto& ra = l.controls[a];
        const auto& rb = l.controls[b];
        return ra.y != rb.y ? ra.y < rb.y : ra.x < rb.x;
    });
    return out;
}

bool track_fx_head_wide(const Rect& head) noexcept
{
    return head.w >= track_fx::head_wide_min;
}

Rect track_fx_head_on(const Rect& head) noexcept
{
    return track_fx_head_wide(head) ? Rect{head.x, head.y, std::min(44, head.w), head.h} : head;
}

TrackFxLayout layout_track_fx(int width, BottomHeight height, std::size_t page)
{
    using namespace track_fx;
    TrackFxLayout l;
    l.height = height;
    l.page = std::min<std::size_t>(page, track_fx_pages - 1);
    const int W = std::max(width, 0);
    const int H = static_cast<int>(height);
    const bool folded = height == BottomHeight::folded;
    const bool grown = height == BottomHeight::grown;
    const int y0 = pad;
    const int ih = H - 2 * pad;
    int right = W - pad;
    if (folded) {
        const int ry = (H - 44) / 2;
        l.chain = Rect{pad, ry, chain_w, 44};
        l.height_tile = Rect{W - pad - 44, ry, 44, 44};
        right = l.height_tile.x - gap;
        // The channel end, one row: meter (CLIP), COMP ON, GR, Level,
        // MUTE/SOLO (as wide as MUTE and SOLO were, ADR 0332), CUE. The sends' amounts went (issue #219, ADR 0248): the 8
        // heads keep 70 px at 1280.
        constexpr int g = 6;
        const int end_w = 44 + g + 44 + g + 10 + g + 104 + g + 44 + g + 44 + g + 44;
        l.end = Rect{right - end_w, ry, end_w, 44};
        int x = l.end.x;
        const auto take = [&](int w) {
            const Rect r{x, ry, w, 44};
            x += w + g;
            return r;
        };
        l.meter = take(44);
        l.clip = l.meter;
        l.comp_on = take(44);
        l.comp_gr = take(10);
        l.ctl[static_cast<std::size_t>(EndCtl::level)] = take(104);
        l.mute_solo = take(44 + g + 44);
        l.cue = take(44);
        // All 8 heads in one row, no paging (ADR 0248).
        const int left = l.chain.right() + gap;
        const int space = l.end.x - gap - left;
        constexpr int n = static_cast<int>(track_fx_slots);
        const int hw = std::min(slot_max, std::max(44, (space - (n - 1) * head_gap) / n));
        l.slots_area = Rect{left, ry, n * hw + (n - 1) * head_gap, 44};
        for (std::size_t i = 0; i < track_fx_slots; ++i) {
            l.slots[i] = Rect{left + static_cast<int>(i) * (hw + head_gap), ry, hw, 44};
        }
        return l;
    }

    // The CHAIN column (ADR 0255): CHAIN, VIEW, PAGE and HEIGHT, 44 px each at
    // 220; at 400 CHAIN 64, the track and the count under it, VIEW and PAGE
    // 56. VIEW's place is kept (issue #225 builds it), so PAGE stays put.
    const int bh = grown ? 56 : 44;
    l.chain = Rect{pad, y0, chain_w, grown ? 64 : 44};
    int cy = l.chain.bottom() + gap;
    if (grown) {
        l.info = Rect{pad, cy, chain_w, 60};
        cy = l.info.bottom() + gap;
    }
    l.view = Rect{pad, cy, chain_w, bh};
    l.page_tile = Rect{pad, l.view.bottom() + gap, chain_w, bh};
    l.height_tile = Rect{pad, H - pad - 44, chain_w, 44};

    // 4 full slots (0115's fluid ones), the peek, the channel end. The slots
    // are sized first against the narrowest end and peek.
    const int left = l.chain.right() + gap;
    const int end_min = comp_w + gap + out_min + gap + mix_min;
    const int space = right - left - end_min - gap - peek_min - gap;
    const int sw = std::min(slot_max, std::max(44, (space - 3 * slot_gap) / 4));
    const int slots_w = 4 * sw + 3 * slot_gap;
    const int room = right - left - slots_w - gap; // the peek, a gap, the end

    // The channel end at its narrowest, then (issue #221, ADR 0248, 0256)
    // what is left over the peek's 100 px widens it: the output to 76 px,
    // COMP's knobs to 60 (their labels whole), the mix column to 126; the
    // peek takes the rest (about 180 px at 1920), up to a slot's width, and
    // the mix column anything past that.
    int extra = std::max(0, room - gap - end_min - peek_min);
    const auto take_extra = [&](int want) {
        const int got = std::clamp(want, 0, extra);
        extra -= got;
        return got;
    };
    const int out = out_min + take_extra(out_w - out_min);
    const int ck = 44 + take_extra(3 * (comp_knob_max - 44)) / 3;
    int mix_w = mix_min + take_extra(mix_max - mix_min);
    const int peek_w = std::min(peek_max, peek_min + extra);
    mix_w += std::max(0, room - gap - peek_w - (3 * ck + 2 * 4 + 4 + 10) - gap - out - gap - mix_w);

    const int sx = l.page == 0 ? left : left + peek_w + gap;
    const int px = l.page == 0 ? left + slots_w + gap : left;
    l.slots_area = Rect{sx, y0, slots_w, ih};
    for (std::size_t k = 0; k < track_fx_page_slots; ++k) {
        l.slots[l.page * track_fx_page_slots + k] = Rect{sx + static_cast<int>(k) * (sw + slot_gap), y0, sw, ih};
    }
    // The peek: the title (a tap turns the page), the hidden page's 4 heads.
    l.peek = Rect{px, y0, peek_w, ih};
    l.peek_title = Rect{px, y0, peek_w, peek_title_h};
    const int hy = y0 + peek_title_h + 4;
    const int hh = std::max(44, (y0 + ih - hy - 3 * head_gap) / 4);
    const std::size_t hidden = 1 - l.page;
    for (std::size_t k = 0; k < track_fx_page_slots; ++k) {
        l.peek_heads[hidden * track_fx_page_slots + k] = Rect{px, hy + static_cast<int>(k) * (hh + head_gap), peek_w, hh};
    }

    // The channel end, right-aligned.
    const int cw = 3 * ck + 2 * 4 + 4 + 10;
    const int end_w = cw + gap + out + gap + mix_w;
    l.end = Rect{right - end_w, y0, end_w, ih};

    // COMP.
    const int x0 = l.end.x;
    l.comp_on = Rect{x0, y0, 44, 44};
    l.comp_head = Rect{x0 + 48, y0, cw - 48, 44};
    const int kh = label_h + 44;
    const int r1 = y0 + 48;
    const int r2 = r1 + kh + 4;
    const auto at = [&](EndCtl c) -> Rect& { return l.ctl[static_cast<std::size_t>(c)]; };
    at(EndCtl::comp_thresh) = Rect{x0, r1, ck, kh};
    at(EndCtl::comp_ratio) = Rect{x0 + (ck + 4), r1, ck, kh};
    at(EndCtl::comp_makeup) = Rect{x0 + 2 * (ck + 4), r1, ck, kh};
    at(EndCtl::comp_attack) = Rect{x0, r2, ck, kh};
    at(EndCtl::comp_release) = Rect{x0 + (ck + 4), r2, ck, kh};
    l.comp_auto = Rect{x0 + 2 * (ck + 4), r2, ck, kh};
    l.comp_gr = Rect{x0 + 3 * (ck + 4), r1 + label_h, 10, 2 * kh + 4 - label_h};
    if (grown) {
        const int r3 = r2 + kh + 8;
        at(EndCtl::comp_knee) = Rect{x0, r3, ck, kh};
        const int curve = cw - (ck + 4);
        l.comp_curve = Rect{x0 + ck + 4, r3 + label_h, curve, std::min(curve, y0 + ih - (r3 + label_h))};
    }

    // The output: Level and the meter, the history (400), CLIP / peak.
    const int x1 = x0 + cw + gap;
    l.clip = Rect{x1, y0 + ih - 44, out, 44};
    int out_bottom = l.clip.y - 4;
    if (grown) {
        l.history = Rect{x1, out_bottom - history_h, out, history_h};
        out_bottom = l.history.y - 4;
    }
    at(EndCtl::level) = Rect{x1, y0, 44, out_bottom - y0};
    l.meter = Rect{x1 + 48, y0 + label_h, out - 48, out_bottom - y0 - label_h};

    // The mix column (ADR 0248): a full-width Pan, MUTE/SOLO (ADR 0332)
    // and CUE stacked under it, sharing the room of three buttons (126 x 48 at 1920, 92 x 48 at 1280); at 400
    // F4 MASTER at its foot.
    const int x2 = x1 + out + gap;
    at(EndCtl::pan) = Rect{x2, y0, mix_w, 44};
    constexpr int two_h = (3 * mix_button_h + 2 * mix_gap - mix_gap) / 2; // 75
    l.mute_solo = Rect{x2, at(EndCtl::pan).bottom() + mix_gap, mix_w, two_h};
    l.cue = Rect{x2, l.mute_solo.bottom() + mix_gap, mix_w, two_h};
    if (grown) {
        l.master = Rect{x2, y0 + ih - 44, mix_w, 44};
    }
    return l;
}

TrackFxStripLayout layout_track_fx_strip(const TrackFxLayout& tab)
{
    using namespace track_fx;
    TrackFxStripLayout s;
    const int x = tab.chain.right() + gap;
    const int w = std::max(0, tab.end.right() - x);
    if (tab.height == BottomHeight::folded) {
        s.bar = Rect{x, 4, w, 56}; // 56 of the row's 64 px: its buttons stay 44 px or more
        return s;
    }
    const int y0 = tab.chain.y;
    s.bar = Rect{x, y0, w, strip_bar_h};
    s.hint = Rect{x, s.bar.bottom() + 6, w, 14};
    const int hy = s.hint.bottom() + 6;
    constexpr int n = static_cast<int>(track_fx_slots);
    const int hw = std::max(44, (w - (n - 1) * head_gap) / n);
    for (std::size_t i = 0; i < track_fx_slots; ++i) {
        s.heads[i] = Rect{x + static_cast<int>(i) * (hw + head_gap), hy, hw, strip_head_h};
    }
    s.note = Rect{x, hy + strip_head_h + 6, w, 14};
    return s;
}

TrackFxKeyLayout layout_track_fx_key(const TrackFxStripLayout& strip)
{
    // Issue #257: the add strip's room (the buttons, the hint and the heads),
    // its title and CANCEL as + ADD's; the options in two rows between.
    TrackFxKeyLayout l;
    const auto& bar = strip.bar;
    if (strip.heads[0].empty()) {
        return l; // folded: none
    }
    const int bottom = strip.heads[0].bottom();
    const Rect area{bar.x, bar.y, bar.w, bottom - bar.y};
    const int title_w = std::min(150, area.w / 4);
    const int cancel_w = std::min(96, area.w / 6);
    l.title = Rect{area.x, area.y, title_w, area.h};
    l.cancel = Rect{area.right() - cancel_w, area.y, cancel_w, area.h};
    const int x = l.title.right() + track_fx::slot_gap;
    const int span = l.cancel.x - track_fx::slot_gap - x;
    constexpr int cols = 9; // COMP: SELF and 8 tracks over the other 8; GATE: DRY, SELF and 7 over 9
    constexpr int g = track_fx::slot_gap;
    const int w = (span - (cols - 1) * g) / cols;
    const int h = (area.h - g) / 2;
    for (std::size_t k = 0; k < l.options.size(); ++k) {
        const int c = static_cast<int>(k) % cols;
        const int r = static_cast<int>(k) / cols;
        l.options[k] = Rect{x + c * (w + g), area.y + r * (h + g), w, h};
    }
    l.hint = strip.note;
    return l;
}

TrackFxStepsLayout layout_track_fx_steps(const TrackFxLayout& tab)
{
    using namespace track_fx;
    TrackFxStepsLayout l;
    if (tab.height == BottomHeight::folded) {
        return l;
    }
    const int x = tab.chain.right() + gap;
    const int w = std::max(0, tab.end.right() - x);
    const int y = tab.chain.y;
    const int h = tab.end.h;
    const int top = tab.height == BottomHeight::grown ? 96 : 68;
    const int title_w = std::min(150, w / 4);
    const int done_w = std::min(96, w / 6);
    l.title = Rect{x, y, title_w, top};
    l.done = Rect{x + w - done_w, y, done_w, top};
    const int px = l.title.right() + slot_gap;
    const int span = l.done.x - slot_gap - px;
    constexpr int n = static_cast<int>(chop_pattern_count);
    const int pw = (span - (n - 1) * slot_gap) / n;
    for (int k = 0; k < n; ++k) {
        l.patterns[static_cast<std::size_t>(k)] = Rect{px + k * (pw + slot_gap), y, pw, top};
    }
    constexpr int tile_h = label_h + 44;
    const int tiles_y = y + h - tile_h;
    l.steps = Rect{x, y + top + gap, w, tiles_y - 4 - (y + top + gap)};
    constexpr int tiles = static_cast<int>(chop_ctls.size()) - 1;
    const int tile_w = (w - (tiles - 1) * slot_gap) / tiles;
    int at = 0;
    for (std::size_t k = 0; k < chop_ctls.size(); ++k) {
        if (chop_ctls[k].key != "pattern") {
            l.controls[k] = Rect{x + at++ * (tile_w + slot_gap), tiles_y, tile_w, tile_h};
        }
    }
    return l;
}

TrackFxSpectrumLayout layout_track_fx_spectrum(const TrackFxLayout& tab)
{
    using namespace track_fx;
    TrackFxSpectrumLayout s;
    if (tab.height == BottomHeight::folded) {
        return s;
    }
    // The slots' and the peek's room, whichever side the peek is on.
    const int x = std::min(tab.slots_area.x, tab.peek.x);
    const int right = std::max(tab.slots_area.right(), tab.peek.right());
    s.area = Rect{x, tab.slots_area.y, right - x, tab.slots_area.h};
    const int hh = tab.height == BottomHeight::grown ? spec_head_h_grown : spec_head_h;
    constexpr int n = static_cast<int>(track_fx_slots);
    const int hw = std::max(44, (s.area.w - (n - 1) * head_gap) / n);
    for (std::size_t i = 0; i < track_fx_slots; ++i) {
        s.heads[i] = Rect{x + static_cast<int>(i) * (hw + head_gap), s.area.y, hw, hh};
    }
    const int py = s.area.y + hh + spec_gap;
    s.plot = Rect{x, py, s.area.w, std::max(0, s.area.bottom() - py)};
    s.post = Rect{s.plot.right() - 4 - spec_tap_w, py + 4, spec_tap_w, 44};
    s.pre = Rect{s.post.x - 4 - spec_tap_w, py + 4, spec_tap_w, 44};
    return s;
}

TrackFxAddLayout layout_track_fx_add(Rect area, bool paste)
{
    TrackFxAddLayout l;
    const int h = std::min(area.h, 88);
    const int title_w = std::min(150, area.w / 4);
    const int cancel_w = std::min(96, area.w / 6);
    l.title = Rect{area.x, area.y, title_w, h};
    l.cancel = Rect{area.right() - cancel_w, area.y, cancel_w, h};
    int x = l.title.right() + track_fx::slot_gap;
    const int span = l.cancel.x - track_fx::slot_gap - x;
    const int n = static_cast<int>(track_fx_addable.size());
    // Issue #231: PASTE first, one and a half types wide (2 halves of n + 1.5).
    const int w = paste ? (2 * (span - n * track_fx::slot_gap)) / (2 * n + 3)
                        : (span - (n - 1) * track_fx::slot_gap) / n;
    if (paste) {
        l.paste = Rect{x, area.y, w + w / 2, h};
        x = l.paste.right() + track_fx::slot_gap;
    }
    for (int i = 0; i < n; ++i) {
        l.types[static_cast<std::size_t>(i)] = Rect{x + i * (w + track_fx::slot_gap), area.y, w, h};
    }
    return l;
}

// ---------------------------------------------------------------------------
// Modes

void TrackFxUi::tap_add(std::size_t slot) noexcept
{
    if (slot < track_fx_slots) {
        mode_ = Mode::add;
        strip_ = slot;
    }
}

void TrackFxUi::long_press(std::size_t slot) noexcept
{
    if (slot < track_fx_slots) {
        mode_ = Mode::edit;
        strip_ = slot;
    }
}

void TrackFxUi::replace() noexcept
{
    if (mode_ == Mode::edit) {
        mode_ = Mode::replace;
    }
}

void TrackFxUi::open_key(std::size_t slot) noexcept
{
    if (slot < track_fx_slots) { // issue #257: validate() closes it unless a COMP or a GATE is there
        mode_ = Mode::key;
        strip_ = slot;
        picked_.reset();
    }
}

void TrackFxUi::open_steps(std::size_t slot) noexcept
{
    if (slot < track_fx_slots) { // issue #338: validate() closes it unless a CHOP is there
        mode_ = Mode::steps;
        strip_ = slot;
        picked_.reset();
    }
}

void TrackFxUi::back() noexcept
{
    mode_ = Mode::slots;
}

void TrackFxUi::moved(int direction) noexcept
{
    const auto to = static_cast<std::ptrdiff_t>(strip_) + direction;
    if (to >= 0 && to < static_cast<std::ptrdiff_t>(track_fx_slots)) {
        strip_ = static_cast<std::size_t>(to);
        show(strip_); // after DONE the effect is on the page shown
    }
}

void TrackFxUi::swapped(std::size_t with) noexcept
{
    if (with < track_fx_slots) {
        strip_ = with;
        show(with);
    }
}

void TrackFxUi::show(std::size_t slot) noexcept
{
    if (slot < track_fx_slots) {
        page_ = track_fx_page_of(slot);
        view_ = View::slots; // issue #225
    }
}

void TrackFxUi::toggle_view() noexcept
{
    set_view(view_ == View::slots ? View::spectrum : View::slots);
}

void TrackFxUi::set_view(View view) noexcept
{
    view_ = view;
    mode_ = Mode::slots; // the strips close (ADR 0255's mockup)
}

TrackFxSpectrumWants track_fx_spectrum_wants(bool shown, BottomHeight height, const TrackFxUi& ui,
                                             bool eq_picture_shown) noexcept
{
    TrackFxSpectrumWants w;
    if (!shown || height == BottomHeight::folded) {
        return w;
    }
    const bool grown = height == BottomHeight::grown;
    if (ui.view() == TrackFxUi::View::spectrum && ui.mode() == TrackFxUi::Mode::slots) {
        w.post = !ui.pre() || grown;
        w.pre = ui.pre() || grown;
    } else if (ui.view() == TrackFxUi::View::slots && grown && eq_picture_shown) {
        w.post = true;
    }
    return w;
}

std::string track_fx_spectrum_label(const std::string& track, bool pre, bool dashed_other)
{
    std::string s = track + (pre ? " PRE (BEFORE FX)" : " POST (INTO MAIN)");
    if (dashed_other) {
        s += pre ? " \xc2\xb7 POST DASHED" : " \xc2\xb7 PRE DASHED";
    }
    return s;
}

void TrackFxUi::close_on(std::size_t slot) noexcept
{
    mode_ = Mode::slots;
    show(slot);
}

void TrackFxUi::validate(const engine::FxChainStatus& chain) noexcept
{
    // Issue #230: the pick stays only on a filled slot of the page shown, in
    // SLOTS with no strip open.
    if (picked_ && (mode_ != Mode::slots || view_ != View::slots || *picked_ >= track_fx_slots ||
                    chain.slots[*picked_].type == EffectType::none || track_fx_page_of(*picked_) != page_)) {
        picked_.reset();
    }
    if (undo_ && (undo_->at >= track_fx_slots || chain.slots[undo_->at].type != undo_->type)) {
        undo_.reset(); // the chain changed under it: nothing to take back
    }
    if (paste_ && (paste_->slot >= track_fx_slots || chain.slots[paste_->slot].type != paste_->type)) {
        paste_.reset(); // issue #231: the pasted effect went
    }
    if (mode_ == Mode::slots || strip_ >= track_fx_slots) {
        return;
    }
    const bool filled = chain.slots[strip_].type != EffectType::none;
    if ((mode_ == Mode::add && filled) || (mode_ != Mode::add && !filled) ||
        (mode_ == Mode::key && !engine::effect_has_key(chain.slots[strip_].type)) || // issue #257, #336: a COMP's or a GATE's
        (mode_ == Mode::steps && chain.slots[strip_].type != EffectType::chop)) {      // issue #338
        mode_ = Mode::slots;
    }
}

// ---------------------------------------------------------------------------
// PICK + ARROWS (issue #230, ADR 0266)

bool TrackFxUi::pick(std::size_t slot, const engine::FxChainStatus& chain, double now_ms) noexcept
{
    if (slot >= track_fx_slots || mode_ != Mode::slots || view_ != View::slots ||
        chain.slots[slot].type == EffectType::none) {
        return false;
    }
    touched_ = slot;
    if (picked_ == slot) {
        picked_.reset(); // a tap on the picked one's name ends it
        return false;
    }
    picked_ = slot;
    page_ = track_fx_page_of(slot);
    pick_until_ = now_ms + track_fx::pick_timeout_ms;
    return true;
}

void TrackFxUi::touched(std::size_t slot) noexcept
{
    if (slot < track_fx_slots) {
        touched_ = slot;
    }
}

void TrackFxUi::follow_page(std::size_t from, std::size_t to) noexcept
{
    if (view_ == View::slots && track_fx_page_of(from) != track_fx_page_of(to)) {
        page_ = track_fx_page_of(to);
    }
}

void TrackFxUi::flash(std::size_t slot, double now_ms) noexcept
{
    if (slot < track_fx_slots) {
        flash_ = slot;
        flash_until_ = now_ms + track_fx::move_flash_ms;
    }
}

void TrackFxUi::moved_fx(std::size_t from, int direction, const engine::FxChainStatus& after, std::size_t track,
                         double now_ms, bool folded)
{
    const auto to_i = static_cast<std::ptrdiff_t>(from) + direction;
    if (from >= track_fx_slots || to_i < 0 || to_i >= static_cast<std::ptrdiff_t>(track_fx_slots)) {
        return;
    }
    const auto to = static_cast<std::size_t>(to_i);
    if (picked_ == from) {
        picked_ = to;
        pick_until_ = now_ms + track_fx::pick_timeout_ms;
    }
    touched_ = to;
    const auto page_before = page_;
    follow_page(from, to);
    flash(to, now_ms);
    note_ = track_fx_move_note(after, from, to, page_ != page_before && !folded);
    note_until_ = now_ms + track_fx::move_undo_ms;
    paste_.reset(); // issue #231: one step, the last action's
    // One run: the same effect of the same track, moved again while UNDO is offered.
    if (undo_ && undo_->track == track && undo_->at == from) {
        undo_->at = to;
    } else {
        undo_ = UndoRun{track, from, to, after.slots[to].type};
    }
    if (undo_->at == undo_->from) {
        undo_.reset(); // back where it began: nothing to undo
    }
}

std::optional<TrackFxUi::UndoMove> TrackFxUi::undo_move(const engine::FxChainStatus& chain, std::size_t track,
                                                        double now_ms) const noexcept
{
    if (!undo_ || undo_->track != track || now_ms >= note_until_ || undo_->at >= track_fx_slots ||
        chain.slots[undo_->at].type != undo_->type || undo_->at == undo_->from) {
        return std::nullopt;
    }
    return UndoMove{undo_->at, undo_->from};
}

void TrackFxUi::undone(const UndoMove& undo, const engine::FxChainStatus& after, double now_ms, bool folded)
{
    if (undo.at >= track_fx_slots || undo.to >= track_fx_slots) {
        return;
    }
    if (picked_ == undo.at) {
        picked_ = undo.to;
        pick_until_ = now_ms + track_fx::pick_timeout_ms;
    }
    touched_ = undo.to;
    const auto page_before = page_;
    follow_page(undo.at, undo.to);
    flash(undo.to, now_ms);
    note_ = track_fx_undo_note(after, undo.to, page_ != page_before && !folded);
    note_until_ = now_ms + track_fx::undone_note_ms;
    undo_.reset();
}

bool TrackFxUi::expire(double now_ms, bool hold) noexcept
{
    bool changed = false;
    if (hold) {
        // Learning: the pick and UNDO wait (their time starts again after).
        if (picked_) {
            pick_until_ = std::max(pick_until_, now_ms + track_fx::pick_timeout_ms);
        }
        if (!note_.empty()) {
            note_until_ = std::max(note_until_, now_ms + track_fx::move_undo_ms);
        }
    }
    if (picked_ && now_ms >= pick_until_) {
        picked_.reset();
        changed = true;
    }
    if (flash_ && now_ms >= flash_until_) {
        flash_.reset();
        changed = true;
    }
    if (!note_.empty() && now_ms >= note_until_) {
        note_.clear();
        undo_.reset();
        paste_.reset();
        changed = true;
    }
    return changed;
}

void TrackFxUi::forget_moves() noexcept
{
    picked_.reset();
    touched_.reset();
    flash_.reset();
    note_.clear();
    undo_.reset();
    paste_.reset();
}

// ---------------------------------------------------------------------------
// COPY / PASTE (issue #231; ADR 0268, 0270)

void TrackFxUi::copied(std::string note, double now_ms)
{
    note_ = std::move(note);
    note_until_ = now_ms + track_fx::copy_note_ms;
    undo_.reset(); // the box says one thing
    paste_.reset();
}

void TrackFxUi::pasted(std::size_t slot, engine::EffectType type, std::size_t track, std::string note, double now_ms)
{
    if (slot >= track_fx_slots) {
        return;
    }
    touched_ = slot;
    if (picked_) {
        pick_until_ = now_ms + track_fx::pick_timeout_ms;
    }
    flash(slot, now_ms);
    note_ = std::move(note);
    note_until_ = now_ms + track_fx::move_undo_ms;
    undo_.reset(); // one step: a move's UNDO goes
    paste_ = UndoPaste{track, slot, type};
}

std::optional<TrackFxUi::UndoPaste> TrackFxUi::undo_paste(const engine::FxChainStatus& chain, std::size_t track,
                                                          double now_ms) const noexcept
{
    if (!paste_ || paste_->track != track || now_ms >= note_until_ || paste_->slot >= track_fx_slots ||
        chain.slots[paste_->slot].type != paste_->type) {
        return std::nullopt;
    }
    return paste_;
}

void TrackFxUi::unpasted(std::size_t slot, std::string note, double now_ms)
{
    if (slot < track_fx_slots) {
        touched_ = slot;
        flash(slot, now_ms);
    }
    note_ = std::move(note);
    note_until_ = now_ms + track_fx::undone_note_ms;
    paste_.reset();
    undo_.reset();
}

TrackFxPickButtons layout_track_fx_pick_buttons(const Rect& slot) noexcept
{
    TrackFxPickButtons b;
    constexpr int h = 44;
    constexpr int gap = 6;
    const int x = slot.x + 4;
    const int w = slot.w - 8;
    const int y = slot.y + track_fx::head_h + gap;
    const bool side = slot.w >= track_fx::pick_name_wide;
    const int need = side ? h : 2 * h + gap;
    if (w < track_fx::tile_min || y + need > slot.bottom()) {
        return b;
    }
    if (side) {
        const int cw = (w - gap) / 3;
        b.copy = Rect{x, y, cw, h};
        b.paste = Rect{x + cw + gap, y, w - cw - gap, h};
    } else {
        b.copy = Rect{x, y, w, h};
        b.paste = Rect{x, y + h + gap, w, h};
    }
    return b;
}

TrackFxPickHead layout_track_fx_pick_head(const Rect& head) noexcept
{
    const int a = std::min(track_fx::arrow_w, head.w / 3);
    const int gap = head.w >= track_fx::pick_name_wide ? 6 : 4;
    TrackFxPickHead p;
    p.left = Rect{head.x, head.y, a, head.h};
    p.right = Rect{head.right() - a, head.y, a, head.h};
    p.name = Rect{head.x + a + gap, head.y, std::max(0, head.w - 2 * (a + gap)), head.h};
    return p;
}

std::string track_fx_move_note(const engine::FxChainStatus& after, std::size_t from, std::size_t to, bool page)
{
    if (from >= track_fx_slots || to >= track_fx_slots || after.slots[to].type == EffectType::none) {
        return {};
    }
    std::string s = track_fx_name(after.slots[to].type) + " TO SLOT " + std::to_string(to + 1);
    if (after.slots[from].type != EffectType::none) {
        s += std::string(dot) + track_fx_name(after.slots[from].type) + " TO " + std::to_string(from + 1);
    }
    if (page) {
        s += std::string(dot) + "PAGE " + track_fx_page_name(track_fx_page_of(to));
    }
    return s;
}

std::string track_fx_undo_note(const engine::FxChainStatus& after, std::size_t to, bool page)
{
    if (to >= track_fx_slots || after.slots[to].type == EffectType::none) {
        return {};
    }
    std::string s = "UNDONE" + std::string(dot) + track_fx_name(after.slots[to].type) + " BACK TO SLOT " +
                    std::to_string(to + 1);
    if (page) {
        s += std::string(dot) + "PAGE " + track_fx_page_name(track_fx_page_of(to));
    }
    return s;
}

std::array<std::string, track_fx_edit_count> track_fx_edit_available(const engine::FxChainStatus& chain, std::size_t slot,
                                                                     EffectType clip)
{
    std::array<std::string, track_fx_edit_count> r{};
    if (clip == EffectType::none) {
        r[static_cast<std::size_t>(TrackFxEdit::paste)] = "NOTHING COPIED"; // issue #231
    }
    if (slot == 0) {
        r[static_cast<std::size_t>(TrackFxEdit::move_left)] = "AT THE START";
    }
    if (slot + 1 >= track_fx_slots) {
        r[static_cast<std::size_t>(TrackFxEdit::move_right)] = "AT THE END";
    }
    bool free_right = false;
    for (std::size_t i = slot + 1; i < track_fx_slots; ++i) {
        free_right = free_right || chain.slots[i].type == EffectType::none;
    }
    if (!free_right) {
        r[static_cast<std::size_t>(TrackFxEdit::duplicate)] = "NO FREE SLOT AFTER IT";
    }
    return r;
}

namespace {

std::string slot_number(std::size_t slot)
{
    return std::to_string(slot + 1);
}

bool filled(const engine::FxChainStatus& chain, std::size_t slot) noexcept
{
    return slot < track_fx_slots && chain.slots[slot].type != EffectType::none;
}

} // namespace

std::array<std::string, track_fx_edit_count> track_fx_edit_details(const engine::FxChainStatus& chain, std::size_t slot,
                                                                   EffectType clip)
{
    auto r = track_fx_edit_available(chain, slot, clip);
    // Issue #231: COPY to the clipboard; PASTE over what is here.
    if (auto& copy = r[static_cast<std::size_t>(TrackFxEdit::copy)]; copy.empty()) {
        copy = "TO THE CLIPBOARD";
    }
    if (auto& paste = r[static_cast<std::size_t>(TrackFxEdit::paste)]; paste.empty()) {
        paste = filled(chain, slot) ? "OVER " + track_fx_name(chain.slots[slot].type) : "INTO SLOT " + slot_number(slot);
    }
    const auto move_text = [&](std::size_t to) {
        if (track_fx_page_of(to) != track_fx_page_of(slot)) {
            return "TO " + slot_number(to) + std::string(dot) + "PAGE " + track_fx_page_name(track_fx_page_of(to));
        }
        return "SWAP WITH " + slot_number(to);
    };
    auto& left = r[static_cast<std::size_t>(TrackFxEdit::move_left)];
    if (left.empty()) {
        left = move_text(slot - 1);
    }
    auto& right = r[static_cast<std::size_t>(TrackFxEdit::move_right)];
    if (right.empty()) {
        right = move_text(slot + 1);
    }
    auto& dup = r[static_cast<std::size_t>(TrackFxEdit::duplicate)];
    if (dup.empty()) {
        // The engine puts the copy in the next slot; what was there moves one
        // right, up to the first empty slot (FxChain::duplicate).
        const std::size_t to = slot + 1;
        if (!filled(chain, to)) {
            dup = track_fx_page_of(to) != track_fx_page_of(slot)
                      ? "TO " + slot_number(to) + std::string(dot) + "PAGE " + track_fx_page_name(track_fx_page_of(to))
                      : "TO SLOT " + slot_number(to);
        } else {
            std::size_t last = to;
            while (filled(chain, last + 1)) {
                ++last;
            }
            dup = "TO " + slot_number(to) + std::string(dot) + slot_number(to) +
                  (last > to ? "-" + slot_number(last) + " MOVE \xe2\x96\xb6" : " MOVES \xe2\x96\xb6");
        }
    }
    auto& rep = r[static_cast<std::size_t>(TrackFxEdit::replace)];
    if (rep.empty()) {
        rep = "PICK A TYPE";
    }
    return r;
}

std::string track_fx_edit_name(TrackFxEdit edit, EffectType clip)
{
    switch (edit) {
    case TrackFxEdit::move_left: return "\xe2\x97\x80 MOVE";
    case TrackFxEdit::move_right: return "MOVE \xe2\x96\xb6";
    case TrackFxEdit::duplicate: return "DUPLICATE";
    case TrackFxEdit::replace: return "REPLACE";
    case TrackFxEdit::copy: return "COPY"; // issue #231
    case TrackFxEdit::paste: return clip == EffectType::none ? std::string("PASTE") : "PASTE " + track_fx_name(clip);
    case TrackFxEdit::count: break;
    }
    return {};
}

std::string track_fx_strip_hint(TrackFxUi::Mode mode, const engine::FxChainStatus& chain, std::size_t slot)
{
    using Mode = TrackFxUi::Mode;
    switch (mode) {
    case Mode::add: {
        const auto free = track_fx_slots - track_fx_count(chain);
        return "OR TAP ANOTHER EMPTY SLOT BELOW" + std::string(dot) + std::to_string(free) + " OF " +
               std::to_string(track_fx_slots) + " FREE";
    }
    case Mode::replace: return "THE NEW EFFECT TAKES SLOT " + slot_number(slot);
    case Mode::key: // issue #257
        if (slot < track_fx_slots && chain.slots[slot].type == EffectType::gate) { // issue #336
            return "DRY: THIS TRACK BEFORE ALL ITS EFFECTS" + std::string(dot) +
                   "SELF: WHAT COMES INTO SLOT " + slot_number(slot) + ", EFFECTS BEFORE IT INCLUDED";
        }
        return "THE TRACK WHOSE SOUND DRIVES THE COMP IN SLOT " + slot_number(slot) + std::string(dot) +
               "DOTTED: NOT IN USE, OR THIS TRACK (SELF)";
    case Mode::edit:
        if (filled(chain, slot)) {
            return "OR TAP A SLOT BELOW: " + track_fx_name(chain.slots[slot].type) + " MOVES THERE (SWAP)";
        }
        return {};
    case Mode::steps: // issue #338: the title says it
    case Mode::slots: break;
    }
    return {};
}

std::string track_fx_swap_note(const engine::FxChainStatus& after, std::size_t from, std::size_t to)
{
    if (!filled(after, to) || from >= track_fx_slots) {
        return {};
    }
    std::string s = track_fx_name(after.slots[to].type) + " MOVED TO SLOT " + slot_number(to);
    if (filled(after, from)) {
        s += ", " + track_fx_name(after.slots[from].type) + " TO SLOT " + slot_number(from);
    }
    return s;
}

std::string track_fx_duplicate_note(const engine::FxChainStatus& after, std::size_t from)
{
    const std::size_t to = from + 1;
    if (!filled(after, to)) {
        return {};
    }
    std::string s = track_fx_name(after.slots[to].type) + " DUPLICATED TO SLOT " + slot_number(to);
    if (track_fx_page_of(to) != track_fx_page_of(from)) {
        s += " (PAGE " + track_fx_page_name(track_fx_page_of(to)) + ")";
    }
    return s;
}

std::vector<std::pair<std::size_t, int>> track_fx_swap_moves(const engine::FxChainStatus& chain, std::size_t a, std::size_t b)
{
    std::vector<std::pair<std::size_t, int>> moves;
    if (a == b || a >= track_fx_slots || b >= track_fx_slots) {
        return moves;
    }
    std::array<bool, track_fx_slots> f{};
    for (std::size_t i = 0; i < track_fx_slots; ++i) {
        f[i] = filled(chain, i);
    }
    if (!f[a] && !f[b]) {
        return moves;
    }
    // Neighbours swapped: lo bubbles up to hi, then what was at hi back down
    // to lo; the slots between end where they were. MOVE moves only a filled
    // slot, so each swap moves whichever side is filled (none: nothing to do).
    const auto swap_next = [&](std::size_t k) {
        if (f[k]) {
            moves.emplace_back(k, +1);
        } else if (f[k + 1]) {
            moves.emplace_back(k + 1, -1);
        }
        std::swap(f[k], f[k + 1]);
    };
    const auto lo = std::min(a, b);
    const auto hi = std::max(a, b);
    for (std::size_t k = lo; k < hi; ++k) {
        swap_next(k);
    }
    for (std::size_t k = hi - 1; k > lo; --k) {
        swap_next(k - 1);
    }
    return moves;
}

// ---------------------------------------------------------------------------
// MIDI learn

std::string track_fx_action_name(const TrackFxAction& a)
{
    using Kd = TrackFxAction::Kind;
    std::string s(prefix);
    if (a.track) {
        const auto t = *a.track + 1;
        s += "t" + std::string(t < 10 ? "0" : "") + std::to_string(t) + "_";
    }
    switch (a.kind) {
    case Kd::bypass: return s + "bypass";
    case Kd::fx_on: return s + "fx" + std::to_string(a.slot + 1) + "_on";
    case Kd::fx_control: return s + "fx" + std::to_string(a.slot + 1) + "_" + a.key;
    case Kd::comp_on: return s + "comp_on";
    case Kd::comp_auto: return s + "comp_auto";
    case Kd::end_knob: return s + comp_key(a.knob);
    case Kd::mute: return s + "mute";
    case Kd::solo: return s + "solo";
    case Kd::mute_solo: return s + "mute_solo";
    case Kd::cue: return s + "cue";
    case Kd::clip: return s + "clip";
    case Kd::page: return std::string(prefix) + "page"; // issue #219: the tab's, never pinned
    case Kd::view: return std::string(prefix) + "view"; // issue #225: the tab's too
    case Kd::spectrum_pre: return std::string(prefix) + "spectrum_pre";
    // Issue #230: the tab's too.
    case Kd::fx_pick: return std::string(prefix) + "fx" + std::to_string(a.slot + 1) + "_pick";
    case Kd::move_left: return std::string(prefix) + "move_left";
    case Kd::move_right: return std::string(prefix) + "move_right";
    case Kd::move_undo: return std::string(prefix) + "move_undo";
    case Kd::copy: return std::string(prefix) + "copy"; // issue #231: the tab's too
    case Kd::paste: return std::string(prefix) + "paste";
    case Kd::fx_step: // issue #338
        return s + "fx" + std::to_string(a.slot + 1) + "_step_" + (a.step < 9 ? "0" : "") + std::to_string(a.step + 1);
    }
    return s;
}

std::optional<TrackFxAction> parse_track_fx_action(std::string_view name)
{
    using Kd = TrackFxAction::Kind;
    if (!name.starts_with(prefix)) {
        return std::nullopt;
    }
    name.remove_prefix(prefix.size());
    TrackFxAction a;
    if (name == "page") { // issue #219 (ADR 0248)
        a.kind = Kd::page;
        return a;
    }
    if (name == "view") { // issue #225 (ADR 0255)
        a.kind = Kd::view;
        return a;
    }
    if (name == "spectrum_pre") {
        a.kind = Kd::spectrum_pre;
        return a;
    }
    // Issue #230 (ADR 0266): the moves and UNDO MOVE.
    if (name == "move_left" || name == "move_right" || name == "move_undo") {
        a.kind = name == "move_left" ? Kd::move_left : name == "move_right" ? Kd::move_right : Kd::move_undo;
        return a;
    }
    if (name == "copy" || name == "paste") { // issue #231 (ADR 0268)
        a.kind = name == "copy" ? Kd::copy : Kd::paste;
        return a;
    }
    if (name.size() > 4 && name[0] == 't' && name[3] == '_') {
        const auto t = number(name.substr(1, 2));
        if (!t || *t < 1 || *t > max_tracks) {
            return std::nullopt;
        }
        a.track = *t - 1;
        name.remove_prefix(4);
    }
    const auto simple = [&](Kd k) {
        a.kind = k;
        return std::optional<TrackFxAction>(a);
    };
    if (name == "bypass") {
        return simple(Kd::bypass);
    }
    if (name == "comp_on") {
        return simple(Kd::comp_on);
    }
    if (name == "comp_auto") {
        return simple(Kd::comp_auto);
    }
    if (name == "mute") {
        return simple(Kd::mute);
    }
    if (name == "solo") {
        return simple(Kd::solo);
    }
    if (name == "mute_solo") {
        return simple(Kd::mute_solo);
    }
    if (name == "cue") {
        return simple(Kd::cue);
    }
    if (name == "clip") {
        return simple(Kd::clip);
    }
    for (std::size_t c = 0; c < end_ctl_count; ++c) {
        if (name == comp_key(static_cast<EndCtl>(c))) {
            a.knob = static_cast<EndCtl>(c);
            return simple(Kd::end_knob);
        }
    }
    if (name.size() < 5 || !name.starts_with("fx") || name[3] != '_') {
        return std::nullopt;
    }
    const auto slot = number(name.substr(2, 1));
    if (!slot || *slot < 1 || *slot > engine::fx_slot_count) { // every engine slot (ADR 0245), shown or not
        return std::nullopt;
    }
    a.slot = *slot - 1;
    const auto rest = name.substr(4);
    if (rest == "on") {
        a.kind = Kd::fx_on;
    } else if (rest == "pick") {
        if (a.track) {
            return std::nullopt; // issue #230: the tab's, never pinned
        }
        a.kind = Kd::fx_pick;
    } else if (rest.size() == 7 && rest.starts_with("step_")) { // issue #338: step_01 .. step_16
        const auto step = number(rest.substr(5));
        if (!step || *step < 1 || *step > chop_steps) {
            return std::nullopt;
        }
        a.kind = Kd::fx_step;
        a.step = *step - 1;
    } else if (known_key(rest)) {
        a.kind = Kd::fx_control;
        a.key = std::string(rest);
    } else {
        return std::nullopt;
    }
    return a;
}

bool is_track_fx_value_action(std::string_view name)
{
    const auto a = parse_track_fx_action(name);
    return a && ((a->kind == TrackFxAction::Kind::fx_control && is_tile_key(a->key)) ||
                 a->kind == TrackFxAction::Kind::end_knob);
}

std::string track_fx_flash_text(const FxSlotStatus& slot, std::size_t ctl, double sample_rate, ModSettingsSpan modulators)
{
    const auto specs = track_fx_controls(slot.type);
    if (ctl >= specs.size()) {
        return {};
    }
    std::string label(specs[ctl].label);
    std::transform(label.begin(), label.end(), label.begin(),
                   [](char c) { return static_cast<char>(std::toupper(static_cast<unsigned char>(c))); });
    const auto st = track_fx_ctl_state(slot, ctl);
    if (specs[ctl].kind == TfxCtlKind::choice) {
        const auto choices = track_fx_ctl_choices(slot.type, ctl);
        const auto i = static_cast<std::size_t>(std::max(0, st.index));
        return i < choices.size() ? label + " " + choices[i] : label;
    }
    const auto text = track_fx_value_text(slot, ctl, st.value, sample_rate, modulators);
    return label + " " + (text ? *text : format_value(track_fx_ctl_value_spec(slot, ctl), st.value));
}

// ---------------------------------------------------------------------------
// Debug

std::optional<TrackFxDemo> parse_track_fx_demo(std::string_view name)
{
    using T = EffectType;
    using Mode = TrackFxUi::Mode;
    TrackFxDemo d;
    d.name = std::string(name);
    const std::vector<std::pair<std::size_t, T>> four{{0, T::tremolo}, {1, T::distortion}, {2, T::bitcrusher},
                                                      {3, T::filter}};
    const std::vector<std::pair<std::size_t, std::pair<std::size_t, float>>> four_params{
        {0, {TremoloEffect::division, 3.0f}}, {0, {TremoloEffect::depth, 0.62f}},
        {0, {TremoloEffect::stereo_phase, 90.0f}}, {1, {DistortionEffect::drive, 18.0f}}, {1, {mix_index, 0.8f}},
        {2, {BitcrusherEffect::bits, 8.0f}}, {2, {BitcrusherEffect::downsample, 4.0f}}, {2, {mix_index, 0.5f}},
        {3, {FilterEffect::cutoff, 2400.0f}}, {3, {FilterEffect::reso, 0.35f}}};
    if (name == "empty") {
        d.meters = false;
    } else if (name == "n4") {
        d.fx = four;
        d.params = four_params;
    } else if (name == "tremolo") {
        d.fx = {{0, T::tremolo}};
        d.params = {{0, {TremoloEffect::division, 3.0f}}, {0, {TremoloEffect::feel, 1.0f}},
                    {0, {TremoloEffect::depth, 0.62f}}, {0, {TremoloEffect::shape, 1.0f}},
                    {0, {TremoloEffect::stereo_phase, 90.0f}}};
    } else if (name == "distortion") {
        d.fx = {{0, T::distortion}};
        d.params = {{0, {DistortionEffect::drive, 24.0f}}, {0, {DistortionEffect::type, 2.0f}},
                    {0, {DistortionEffect::tone, 0.6f}}, {0, {mix_index, 0.8f}}};
    } else if (name == "bitcrusher") {
        d.fx = {{1, T::bitcrusher}};
        d.params = {{1, {BitcrusherEffect::bits, 5.0f}}, {1, {BitcrusherEffect::downsample, 6.0f}},
                    {1, {BitcrusherEffect::dither, 1.0f}}, {1, {mix_index, 0.5f}}};
    } else if (name == "filter") {
        d.fx = {{2, T::filter}};
        d.params = {{2, {FilterEffect::mode, 0.0f}}, {2, {FilterEffect::cutoff, 1800.0f}},
                    {2, {FilterEffect::reso, 0.6f}}, {2, {FilterEffect::slope, 1.0f}}};
    } else if (name == "lofi") { // issue #193
        using L = engine::LofiEffect;
        d.fx = {{0, T::lofi}, {1, T::distortion}};
        d.params = {{0, {L::age, 0.6f}}, {0, {L::wow, 0.3f}},       {0, {L::flutter, 0.2f}},
                    {0, {L::drive, 0.4f}}, {0, {L::hiss, 0.25f}},   {0, {L::crackle, 0.35f}},
                    {0, {L::low_pass, 0.45f}}, {0, {L::high_pass, 0.2f}}, {0, {mix_index, 0.9f}}};
    } else if (name == "autopan") { // issue #215: synced (2 BARS D, the longest name), FREE RANDOM, a TREMOLO
        using A = AutopanEffect;
        d.fx = {{0, T::autopan}, {1, T::autopan}, {2, T::tremolo}};
        d.params = {{0, {A::division, 1.0f}}, {0, {A::feel, 2.0f}},       {0, {A::depth, 0.8f}},
                    {0, {A::phase, 90.0f}},   {1, {A::rate_mode, 1.0f}},  {1, {A::free_hz, 0.35f}},
                    {1, {A::depth, 1.0f}},    {1, {A::shape, 5.0f}},      {1, {A::phase, 180.0f}},
                    {1, {mix_index, 0.85f}}};
    } else if (name == "ratemod") {
        // Issue #305: a TREMOLO on M9 (a STEP), an AUTOPAN on M12 (a RANDOM),
        // a TREMOLO on M3 (OFF), an AUTOPAN on M16 (EMPTY).
        using A = AutopanEffect;
        d.fx = {{0, T::tremolo}, {1, T::autopan}, {2, T::tremolo}, {3, T::autopan}};
        constexpr std::array<float, 4> sources{8.0f, 11.0f, 2.0f, 15.0f};
        for (std::size_t slot = 0; slot < sources.size(); ++slot) {
            d.params.push_back({slot, {A::rate_mode, static_cast<float>(A::rate_mod)}});
            d.params.push_back({slot, {rate_source_index, sources[slot]}});
            d.params.push_back({slot, {A::depth, 0.8f}});
        }
        auto steps = engine::default_modulator_settings(engine::ModType::step);
        constexpr std::array<float, 8> drawn{1.0f, 0.2f, 0.6f, 0.0f, 0.9f, 0.9f, 0.3f, 0.7f};
        for (std::size_t k = 0; k < drawn.size(); ++k) {
            steps.values[engine::step_value_setting(k)] = drawn[k];
        }
        auto off_lfo = engine::default_modulator_settings(engine::ModType::lfo);
        off_lfo.on = false;
        auto rnd = engine::default_modulator_settings(engine::ModType::random);
        rnd.values[static_cast<std::size_t>(engine::RandomSetting::trigger)] =
            static_cast<float>(engine::RandomTrigger::grid);
        d.modulators = {{8, steps}, {2, off_lfo}, {11, rnd}};
    } else if (name == "delayreverb") {
        // Issue #220: DELAY synced with PING; DELAY FREE with HP, LP, Tail on
        // Stop off; REVERB; REVERB frozen.
        using D = DelayEffect;
        using R = ReverbEffect;
        d.fx = {{0, T::delay}, {1, T::delay}, {2, T::reverb}, {3, T::reverb}};
        d.params = {{0, {D::rate, 8.0f}},         {0, {D::feedback, 0.42f}},  {0, {D::ping_pong, 1.0f}},
                    {1, {D::time_mode, 1.0f}},    {1, {D::free_ms, 480.0f}},  {1, {D::feedback, 0.55f}},
                    {1, {D::hp_hz, 240.0f}},      {1, {D::lp_hz, 5200.0f}},   {1, {D::tail_on_stop, 0.0f}},
                    {1, {mix_index, 0.4f}},       {2, {R::size, 0.62f}},      {2, {R::decay, 3.2f}},
                    {2, {R::pre_delay, 24.0f}},   {3, {R::size, 0.8f}},       {3, {R::decay, 8.0f}},
                    {3, {R::damp, 0.6f}},         {3, {R::freeze, 1.0f}},     {3, {mix_index, 0.45f}}};
    } else if (name == "eq") { // issue #228: ADR 0255's head line, a narrow cut at Mix 70%, a TREMOLO
        using E = EqEffect;
        d.fx = {{0, T::eq}, {1, T::eq}, {2, T::tremolo}};
        d.params = {{0, {E::low_cut, 95.0f}},    {0, {E::low_gain, -3.0f}},   {0, {E::low_freq, 120.0f}},
                    {0, {E::mid_gain, 4.0f}},    {0, {E::mid_freq, 1200.0f}}, {0, {E::mid_q, 1.4f}},
                    {0, {E::high_gain, 3.0f}},   {0, {E::high_freq, 9000.0f}}, {1, {E::low_gain, 6.0f}},
                    {1, {E::low_freq, 60.0f}},   {1, {E::mid_gain, -12.0f}},  {1, {E::mid_freq, 3200.0f}},
                    {1, {E::mid_q, 6.0f}},       {1, {E::high_gain, -4.5f}},  {1, {mix_index, 0.7f}}};
        d.demo_audio = true; // issue #225: the track's POST faint behind the curve at 400
    } else if (name == "compfx" || name == "compkey") {
        // Issue #257: a COMP keyed from engine track 5 (KICK_4 on the row of 5
        // tracks) ducking hard; a parallel COMP on SELF with KEY HPF;
        // an EQ after them. compkey: slot 1's KEY list open.
        using C = CompEffect;
        d.fx = {{0, T::comp}, {1, T::comp}, {2, T::eq}};
        d.params = {{0, {C::thresh, -30.0f}}, {0, {C::ratio, 6.0f}},     {0, {C::attack, 2.0f}},
                    {0, {C::release, 180.0f}}, {0, {C::key, 5.0f}},      {1, {C::thresh, -24.0f}},
                    {1, {C::ratio, 8.0f}},     {1, {C::makeup, 6.0f}},   {1, {C::knee, 9.0f}},
                    {1, {C::key_hpf, 120.0f}}, {1, {mix_index, 0.5f}},   {2, {EqEffect::low_gain, -3.0f}},
                    {2, {EqEffect::high_gain, 2.0f}}};
        d.fx_gr = {{0, 6.5f}, {1, 3.0f}};
        d.row = {"LEAD_VOX", "BASS_LOOP", "PAD_IN", "SUB_808", "KICK_4"};
        if (name == "compkey") {
            d.mode = Mode::key;
            d.strip = 0;
        }
    } else if (name == "gatefx" || name == "gatekey" || name == "gateopen") {
        // Issue #336: the gated reverb (a REVERB, a GATE on DRY), a GATE
        // keyed from engine track 5 (KICK_4) closing half-way, one OFF.
        // gateopen: the first one open. gatekey: its KEY list open.
        using G = GateEffect;
        d.fx = {{0, T::reverb}, {1, T::gate}, {2, T::gate}, {3, T::gate}};
        d.params = {{0, {ReverbEffect::decay, 3.2f}}, {0, {mix_index, 0.5f}},    {1, {G::hold, 180.0f}},
                    {1, {G::release, 40.0f}},         {2, {G::threshold, -24.0f}}, {2, {G::attack, 2.0f}},
                    {2, {G::hold, 60.0f}},            {2, {G::release, 250.0f}},   {2, {G::range, -20.0f}},
                    {2, {G::key, 5.0f}},              {2, {G::key_hpf, 120.0f}},   {3, {G::key, 0.0f}}};
        d.off = {3};
        d.fx_gr = {{2, 12.5f}};
        if (name == "gateopen") {
            d.gates_open = {1};
        } else {
            d.fx_gr.push_back({1, 80.0f});
        }
        d.row = {"SNARE", "BASS_LOOP", "PAD_IN", "SUB_808", "KICK_4"};
        if (name == "gatekey") {
            d.mode = Mode::key;
            d.strip = 1;
        }
    } else if (name == "chopfx" || name == "chopsteps" || name == "chopmod") {
        // Issue #338: TRANCE at 1/16, its third step sounding; steps drawn by
        // hand at 1/8 with swing; a modulator on PATTERN, at BREAK now; one
        // OFF at 1/8T (12 of its steps in 4/4).
        using C = ChopEffect;
        d.fx = {{0, T::chop}, {1, T::chop}, {2, T::chop}, {3, T::chop}, {4, T::chop}, {5, T::reverb}};
        d.params = {{0, {C::pattern, 6.0f}},  {1, {C::rate, 0.0f}},     {1, {C::steps, 46425.0f}},
                    {1, {C::pattern, 0.0f}},  {1, {C::swing, 0.33f}},   {1, {C::depth, 0.8f}},
                    {1, {C::smooth, 30.0f}},  {2, {C::pattern, 5.0f}},  {3, {C::rate, 1.0f}},
                    {3, {C::pattern, 3.0f}},  {4, {C::pattern, 8.0f}}};
        d.off = {3};
        d.chops = {{0, 2, -1}, {1, 5, -1}, {2, 8, 7}, {4, 9, -1}};
        if (name != "chopfx") {
            d.mode = Mode::steps;
            d.strip = name == "chopsteps" ? 1 : 2;
        }
    } else if (name == "comp") {
        d.fx = {{0, T::distortion}};
        d.comp = true;
        d.comp_gr_db = 7.5f;
    } else if (name == "mix") { // issue #221: was "sends"; Pan and Level off their defaults
        d.fx = four;
        d.params = four_params;
        d.pan = -0.4f;
        d.level_db = -3.0f;
    } else if (name == "mute") {
        d.fx = four;
        d.mute = true;
    } else if (name == "cue") {
        d.fx = four;
        d.cue = true;
    } else if (name == "clip") {
        d.fx = four;
        d.params = four_params;
        d.clip = true;
        d.level_db = 6.0f;
    } else if (name == "bypass") {
        d.fx = four;
        d.params = four_params;
        d.bypass = true;
    } else if (name == "off") {
        d.fx = four;
        d.params = four_params;
        d.off = {1, 3};
    } else if (name == "edit") {
        d.fx = {{0, T::tremolo}, {1, T::distortion}};
        d.mode = Mode::edit;
        d.strip = 1;
    } else if (name == "add") {
        d.fx = {{0, T::tremolo}};
        d.mode = Mode::add;
        d.strip = 1;
    } else if (name == "replace") {
        d.fx = {{0, T::tremolo}, {1, T::distortion}};
        d.mode = Mode::replace;
        d.strip = 1;
    } else if (name == "n6" || name == "n6p2" || name == "n6add" || name == "n6edit" || name == "spec" || name == "pick" ||
               name == "pickmove" || name == "specpre" || name == "pasteadd" || name == "pasteedit" ||
               name == "pickpaste" || name == "pasted") {
        // Issue #219: 6 of 8 slots, a BITCRUSHER off on page 5-8, 7 and 8 empty.
        using A = AutopanEffect;
        using L = engine::LofiEffect;
        d.fx = {{0, T::filter}, {1, T::distortion}, {2, T::tremolo}, {3, T::lofi}, {4, T::autopan}, {5, T::bitcrusher}};
        d.off = {5};
        d.params = {{0, {FilterEffect::cutoff, 2400.0f}}, {0, {FilterEffect::reso, 0.35f}},
                    {1, {DistortionEffect::drive, 18.0f}}, {1, {mix_index, 0.6f}},
                    {2, {TremoloEffect::division, 3.0f}}, {2, {TremoloEffect::depth, 0.62f}},
                    {3, {L::age, 0.4f}},           {3, {L::wow, 0.3f}},
                    {4, {A::depth, 0.8f}},         {4, {A::phase, 90.0f}},
                    {5, {BitcrusherEffect::bits, 8.0f}}, {5, {BitcrusherEffect::downsample, 4.0f}}};
        if (name == "n6p2") {
            d.page = 1;
        } else if (name == "n6add") {
            d.mode = Mode::add;
            d.strip = 7;
        } else if (name == "n6edit") {
            d.mode = Mode::edit;
            d.strip = 3;
        } else if (name == "spec" || name == "specpre") { // issue #225
            d.spectrum = true;
            d.pre = name == "specpre";
            d.readout_hz = 1200.0;
            d.demo_audio = true;
        } else if (name == "pick") { // issue #230: TREMOLO in slot 3 picked
            d.pick = 2;
        } else if (name == "pickmove") { // LO-FI picked in slot 4, moved to 5 (AUTOPAN to 4, page 5-8)
            d.pick = 3;
            d.pick_moves = 1;
        }
        // Issue #231: a DELAY on the clipboard; + ADD on 7, the edit strip on
        // 4, slot 3 picked, or pasted over slot 3's TREMOLO.
        if (name == "pasteadd" || name == "pasteedit" || name == "pickpaste" || name == "pasted") {
            d.clipboard = T::delay;
        }
        if (name == "pasteadd") {
            d.mode = Mode::add;
            d.strip = 6;
        } else if (name == "pasteedit") {
            d.mode = Mode::edit;
            d.strip = 3;
        } else if (name == "pickpaste") {
            d.pick = 2;
        } else if (name == "pasted") {
            d.paste_at = 2;
        }
    } else {
        return std::nullopt;
    }
    return d;
}

engine::FxSlotStatus track_fx_defaults(EffectType type)
{
    // Issue #231: a chain of its own makes the effect as the engine would.
    engine::FxChain chain;
    if (type == EffectType::none || !chain.set(0, type)) {
        return {};
    }
    return chain.status().slots[0];
}

void demo_track_fx_state(ViewState& state, const TrackFxDemo& demo, std::size_t track, double now_ms)
{
    if (track >= max_tracks) {
        return;
    }
    auto& t = state.tracks[track];
    if (demo.meters) {
        // A slow wobble so the meters move; each slot a bit apart.
        const double phase = now_ms / 1000.0;
        for (std::size_t i = 0; i < t.fx_peak.size(); ++i) {
            const auto v = static_cast<float>(0.35 + 0.25 * std::sin(phase * 2.1 + static_cast<double>(i)));
            t.fx_peak[i] = {v, v * 0.92f};
        }
        const auto out = static_cast<float>(0.5 + 0.2 * std::sin(phase * 1.7));
        t.out_peak = {demo.clip ? 1.12f : out, demo.clip ? 1.05f : out * 0.94f};
        t.bar_peaks = {0.42f, 0.55f, 0.5f, 0.61f, demo.clip ? 1.08f : 0.7f, 0.58f, 0.63f, t.out_peak[0]};
    }
    t.comp_gr_db = demo.comp_gr_db;
    for (const auto& [slot, gr] : demo.fx_gr) { // issue #257
        if (slot < t.fx_gr_db.size()) {
            t.fx_gr_db[slot] = gr;
            t.fx_gr_now_db[slot] = gr;
        }
    }
    for (const auto slot : demo.gates_open) { // issue #336
        if (slot < t.fx_gate_open.size()) {
            t.fx_gate_open[slot] = true;
        }
    }
    if (demo.clip) {
        t.clip_latched = true;
    }
}

} // namespace pun::ui
