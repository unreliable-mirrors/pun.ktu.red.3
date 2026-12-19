// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/mod_targets.hpp>

#include <pun/engine/chop_effect.hpp>
#include <pun/engine/comp_effect.hpp>
#include <pun/engine/gate_effect.hpp>
#include <pun/engine/delay_effect.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/master_limiter.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/reverb_network.hpp>
#include <pun/engine/track_compressor.hpp>
#include <pun/ui/midi_fx_row.hpp>
#include <pun/ui/track_fx.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <span>
#include <string_view>

namespace pun::ui {

namespace {

using engine::ModAddress;
using engine::ModDomain;
using engine::ModType;

template <typename E>
constexpr std::size_t at(E e) noexcept
{
    return static_cast<std::size_t>(e);
}

bool hit(const Rect& r, int x, int y) noexcept
{
    return !r.empty() && x >= r.x && x < r.right() && y >= r.y && y < r.bottom();
}

std::string two(unsigned n) // "05", "12"
{
    char b[16];
    std::snprintf(b, sizeof b, "%02u", n);
    return b;
}

std::string track_prefix(const ModAddress& a, bool sel)
{
    return sel ? std::string("SEL") : "T" + two(static_cast<unsigned>(a.track) + 1);
}

std::string_view pick(std::span<const std::string_view> names, std::size_t i)
{
    return i < names.size() ? names[i] : std::string_view{};
}

std::string param_number(std::size_t param)
{
    return "P" + std::to_string(param + 1);
}

std::string upper(std::string_view s)
{
    std::string out(s);
    for (auto& c : out) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

constexpr std::array<std::string_view, engine::sound_param_count> sound_names{
    "CUTOFF", "RESO", "F ENV", "ATTACK", "DECAY", "SUSTAIN", "RELEASE", "A/B BAL", "B OFFSET",
    // the filter envelope (ADR 0174)
    "F ATTACK", "F DECAY", "F SUSTAIN", "F RELEASE", "F VEL",
    // the oscillators (ADR 0191; SHAPE's shape_a_oct... tiles, issue #169)
    "A OCT", "A CENTS", "B OCT", "B CENTS",
    // FM (ADR 0192; SHAPE's shape_fm_ratio... tiles, issue #171)
    "FM RATIO", "FM FINE", "FM AMOUNT", "FM FDBK", "FM ATTACK", "FM DECAY", "FM SUSTAIN", "FM RELEASE", "FM VEL",
    "VARI", // ADR 0340
    "PITCH", "P.DECAY", // the pitch envelope (ADR 0367)
    "WORDS", "DIRECTION"}; // SPEECH (ADR 0434)
constexpr std::array<std::string_view, engine::channel_param_count> channel_names{"LEVEL", "PAN"};
constexpr std::array<std::string_view, engine::comp_param_count> comp_names{"THRESH", "RATIO",  "ATTACK",
                                                                            "RELEASE", "MAKEUP", "KNEE"};
// TRACK FX by type, by parameter index (effect.hpp).
constexpr std::array<std::string_view, 3> pass_names{"GAIN", "OFFSET", "TAIL"};
constexpr std::array<std::string_view, 8> tremolo_names{"RATE MODE", "DIVISION", "FEEL", "RATE",
                                                        "DEPTH",     "SHAPE",    "PHASE", "LAUNCH"};
constexpr std::array<std::string_view, 5> distortion_names{"DRIVE", "TONE", "TYPE", "AUTO GAIN", "OUTPUT"};
constexpr std::array<std::string_view, 3> bitcrusher_names{"BITS", "DOWNSMP", "DITHER"};
constexpr std::array<std::string_view, 4> filter_names{"MODE", "CUTOFF", "RESO", "SLOPE"};
constexpr std::array<std::string_view, 8> lofi_names{"AGE",  "WOW",     "FLUTTER",  "DRIVE",
                                                     "HISS", "CRACKLE", "LOW-PASS", "HIGH-PASS"}; // issue #193
// DELAY in a slot (issue #220, DelayEffect's indices): FREE's time is the Rate tile's.
constexpr std::array<std::string_view, 8> slot_delay_names{"RATE MODE", "RATE", "RATE", "FDBK",
                                                           "HP",        "LP",   "PING", "TAIL"};
// REVERB in a slot: ReverbEffect's indices are the return's (reverb_names below).
constexpr std::array<std::string_view, 8> eq_names{"LOW CUT",  "LOW GAIN", "LOW FREQ",  "MID GAIN",
                                                   "MID FREQ", "MID Q",    "HIGH GAIN", "HIGH FREQ"}; // issue #228
// COMP in a slot (issue #257, CompEffect's indices: CompParam's, then KEY and KEY HPF).
constexpr std::array<std::string_view, 8> slot_comp_names{"THRESH", "RATIO",  "ATTACK", "RELEASE",
                                                          "MAKEUP", "KNEE",   "KEY",    "KEY HPF"};
// GATE in a slot (issue #335, GateEffect's indices; 5 is unused).
constexpr std::array<std::string_view, 8> gate_names{"THRESH", "ATTACK", "HOLD", "RELEASE", "RANGE", "", "KEY", "KEY HPF"};
// CHOP in a slot (issue #337, ChopEffect's indices).
constexpr std::array<std::string_view, 6> chop_names{"RATE", "PATTERN", "STEPS", "DEPTH", "SMOOTH", "SWING"};
// MIDI FX by type (midi_fx.hpp).
constexpr std::array<std::string_view, 8> arp_names{"MODE", "RATE", "FEEL",  "OCTAVES",
                                                    "GATE", "SWING",    "LATCH", "VELOCITY"}; // issue #304
constexpr std::array<std::string_view, 8> chord_names{"SHAPE",      "INVERSION", "VOICING",  "STRUM",
                                                      "STRUM SYNC", "STRUM DIR", "VEL TILT", "CUSTOM"};
constexpr std::array<std::string_view, 3> offset_names{"OFFSET", "MODE", "SLIDE"}; // ADR 0358
constexpr std::array<std::string_view, 3> glide_names{"TIME", "SYNC", "HOLD"};
constexpr std::array<std::string_view, 2> mfx_pass_names{"TRANSPOSE", "DELAY"};
// REVERB in a slot (ReverbEffect: ReverbParam's indices) and the master.
constexpr std::array<std::string_view, engine::reverb_param_count> reverb_names{"SIZE",  "DECAY",  "PRE", "DAMP",
                                                                                "WIDTH", "FREEZE", "TAIL"};
constexpr std::array<std::string_view, 3> limit_names{"CEILING", "RELEASE", "LOOKAHEAD"};

std::string track_fx_param_name(engine::EffectType type, std::size_t param)
{
    using engine::EffectType;
    if (param == engine::track_fx_mix_param) {
        return "MIX";
    }
    std::string_view n;
    switch (type) {
    case EffectType::pass_through: n = pick(pass_names, param); break;
    case EffectType::tremolo:
    case EffectType::autopan: n = pick(tremolo_names, param); break; // issue #215: the same parameters
    case EffectType::distortion: n = pick(distortion_names, param); break;
    case EffectType::bitcrusher: n = pick(bitcrusher_names, param); break;
    case EffectType::filter: n = pick(filter_names, param); break;
    case EffectType::lofi: n = pick(lofi_names, param); break;
    case EffectType::delay: n = pick(slot_delay_names, param); break; // issue #220
    case EffectType::reverb: n = pick(reverb_names, param); break;
    case EffectType::eq: n = pick(eq_names, param); break; // issue #228
    case EffectType::comp: n = pick(slot_comp_names, param); break; // issue #257
    case EffectType::gate: n = pick(gate_names, param); break; // issue #335
    case EffectType::chop: n = pick(chop_names, param); break; // issue #337
    case EffectType::none: break;
    }
    return n.empty() ? param_number(param) : std::string(n);
}

std::string midi_fx_param_name(engine::MidiFxType type, std::size_t param)
{
    using engine::MidiFxType;
    std::string_view n;
    switch (type) {
    case MidiFxType::arp: n = pick(arp_names, param); break;
    case MidiFxType::chord: n = pick(chord_names, param); break;
    case MidiFxType::offset: n = pick(offset_names, param); break;
    case MidiFxType::glide: n = pick(glide_names, param); break;
    case MidiFxType::pass_through: n = pick(mfx_pass_names, param); break;
    case MidiFxType::none: break;
    }
    return n.empty() ? param_number(param) : std::string(n);
}

// A modulator setting's name: its control's label in the editor (issue
// #121-#123): "RATE", "SMOOTH", "ATTACK", "STEP 3"; the GATE's "GATE LOW",
// "GATE HIGH TO" for every type (issue #299).
std::string modulator_setting_name(ModType type, std::size_t setting)
{
    if (type == ModType::none) {
        return "S" + std::to_string(setting + 1);
    }
    if (type == ModType::step && setting >= engine::step_value_setting(0) &&
        setting < engine::step_value_setting(engine::step_max_count)) {
        return "STEP " + std::to_string(setting - engine::step_value_setting(0) + 1);
    }
    if (type == ModType::lfo && (setting == at(engine::LfoSetting::free_hz) || setting == at(engine::LfoSetting::division))) {
        return "RATE"; // synced or FREE
    }
    const auto s = engine::default_modulator_settings(type);
    const auto find = [&](std::span<const ModCtl> ctls) -> std::string {
        for (const auto c : ctls) {
            if (mod_ctl_setting(c, s) == setting) {
                return upper(mod_ctl_label(c));
            }
        }
        return {};
    };
    if (setting >= engine::mod_type_setting_count) {
        if (const auto g = find(mod_gate_rows().bottom); !g.empty()) {
            return "GATE " + g;
        }
        return "GATE"; // its ON
    }
    auto n = find(mod_type_knobs(type));
    if (n.empty()) {
        n = find(mod_type_choices(type));
    }
    return n.empty() ? "S" + std::to_string(setting + 1) : n;
}

// How a target's value reads.
// lofi_lp / lofi_hp: LO-FI's band knobs, 0..1 read in Hz ("OPEN" at 0; issue #193).
// delay_hp / delay_lp: a slot DELAY's HP and LP in Hz, "OFF" at 20 Hz / 20 kHz (issue #220).
// eq_cut: EQ's low cut in Hz, "OFF" at its bottom; q: "Q 0.70" (issue #228).
// comp_hpf: a slot COMP's KEY HPF in Hz, "OFF" at its bottom (issue #257).
// vari: "1.00X", as its SHAPE tile (issue #297).
// chop_rate, chop_pattern: CHOP's choices by name, "1/16" and "TRANCE" (issue #337).
// speech_words, speech_direction: SPEECH's WORDS and DIRECTION by name, the
// part the position lands in, "PHRASE" and "REV" (issue #423).
// arp_rate: the ARP's Rate by name, "1 BAR" .. "1/32" (issue #437).
enum class Fmt : std::uint8_t {
    plain, db, hz, ms, seconds, pct, pan, oct, st, deg, ratio, bits, times, tilt, tone, lofi_lp, lofi_hp, delay_hp, delay_lp,
    eq_cut, q, comp_hpf, vari, gate_db, chop_rate, chop_pattern, speech_words, speech_direction, arp_rate
};

Fmt fmt_of(const ModAddress& a, std::uint8_t kind) noexcept
{
    switch (a.domain) {
    case ModDomain::channel: return a.param == at(engine::ChannelParam::pan) ? Fmt::pan : Fmt::db;
    case ModDomain::sound:
        switch (static_cast<engine::SoundParam>(a.param)) {
        case engine::SoundParam::cutoff: return kind == engine::sound_cutoff_key_kind ? Fmt::st : Fmt::hz; // issue #440
        case engine::SoundParam::filter_env: return Fmt::oct;
        case engine::SoundParam::attack:
        case engine::SoundParam::decay:
        case engine::SoundParam::release:
        case engine::SoundParam::filter_attack:
        case engine::SoundParam::filter_decay:
        case engine::SoundParam::filter_release:
        case engine::SoundParam::fm_attack: // issue #171
        case engine::SoundParam::fm_decay:
        case engine::SoundParam::fm_release:
        case engine::SoundParam::pitch_decay: return Fmt::seconds; // issue #333
        case engine::SoundParam::fm_ratio: return Fmt::times;
        case engine::SoundParam::fm_fine:
        case engine::SoundParam::fm_amount: return Fmt::plain;
        case engine::SoundParam::fm_feedback: return Fmt::pct; // as its tile, 0-100%
        case engine::SoundParam::b_offset:
        case engine::SoundParam::pitch_env: return Fmt::st; // issue #333
        case engine::SoundParam::vari: return Fmt::vari;
        case engine::SoundParam::speech_words: return Fmt::speech_words; // issue #423
        case engine::SoundParam::speech_direction: return Fmt::speech_direction;
        case engine::SoundParam::a_oct:
        case engine::SoundParam::b_oct: return Fmt::oct;
        case engine::SoundParam::a_cents:
        case engine::SoundParam::b_cents: return Fmt::plain;
        default: return Fmt::pct;
        }
    case ModDomain::track_fx: {
        using engine::EffectType;
        if (a.param == engine::track_fx_mix_param) {
            return Fmt::pct;
        }
        switch (static_cast<EffectType>(kind)) {
        case EffectType::tremolo:
            return a.param == engine::TremoloEffect::free_hz        ? Fmt::hz
                   : a.param == engine::TremoloEffect::stereo_phase ? Fmt::deg
                                                                    : Fmt::pct;
        case EffectType::autopan: // issue #215: FREE Hz, DEPTH %, PHASE in degrees
            return a.param == engine::AutopanEffect::free_hz ? Fmt::hz
                   : a.param == engine::AutopanEffect::phase ? Fmt::deg
                                                             : Fmt::pct;
        case EffectType::distortion: return a.param == engine::DistortionEffect::tone ? Fmt::tone : Fmt::db;
        case EffectType::bitcrusher: return a.param == engine::BitcrusherEffect::bits ? Fmt::bits : Fmt::times;
        case EffectType::filter: return a.param == engine::FilterEffect::cutoff ? Fmt::hz : Fmt::pct;
        case EffectType::lofi:
            return a.param == engine::LofiEffect::low_pass    ? Fmt::lofi_lp
                   : a.param == engine::LofiEffect::high_pass ? Fmt::lofi_hp
                                                              : Fmt::pct;
        case EffectType::delay: // issue #220: FREE ms, Fdbk %, HP and LP in Hz
            return a.param == engine::DelayEffect::free_ms ? Fmt::ms
                   : a.param == engine::DelayEffect::hp_hz ? Fmt::delay_hp
                   : a.param == engine::DelayEffect::lp_hz ? Fmt::delay_lp
                                                           : Fmt::pct;
        case EffectType::reverb: // issue #220: Decay in seconds, Pre in ms, Size, Damp, Width %
            return a.param == engine::ReverbEffect::decay       ? Fmt::seconds
                   : a.param == engine::ReverbEffect::pre_delay ? Fmt::ms
                                                                : Fmt::pct;
        case EffectType::eq: { // issue #228: Hz, dB and Q, the low cut OFF at its bottom
            using E = engine::EqEffect;
            switch (a.param) {
            case E::low_cut: return Fmt::eq_cut;
            case E::low_gain:
            case E::mid_gain:
            case E::high_gain: return Fmt::db;
            case E::mid_q: return Fmt::q;
            default: return Fmt::hz;
            }
        }
        case EffectType::comp: { // issue #257: the channel COMP's units; KEY HPF in Hz, OFF at its bottom
            using C = engine::CompEffect;
            switch (a.param) {
            case C::ratio: return Fmt::ratio;
            case C::attack:
            case C::release: return Fmt::ms;
            case C::key_hpf: return Fmt::comp_hpf;
            case C::key: return Fmt::plain;
            default: return Fmt::db;
            }
        }
        case EffectType::gate: { // issue #335: dB down to -80, ms; KEY HPF as COMP's
            using G = engine::GateEffect;
            switch (a.param) {
            case G::threshold:
            case G::range: return Fmt::gate_db;
            case G::key_hpf: return Fmt::comp_hpf;
            case G::key: return Fmt::plain;
            default: return Fmt::ms;
            }
        }
        case EffectType::chop: { // issue #337: the choices by name, DEPTH and SWING %, SMOOTH ms
            using C = engine::ChopEffect;
            switch (a.param) {
            case C::rate: return Fmt::chop_rate;
            case C::pattern: return Fmt::chop_pattern;
            case C::smooth: return Fmt::ms;
            case C::steps: return Fmt::plain;
            default: return Fmt::pct;
            }
        }
        default: return Fmt::plain;
        }
    }
    case ModDomain::midi_fx: {
        using engine::MidiFxType;
        switch (static_cast<MidiFxType>(kind)) {
        case MidiFxType::arp: // gate, swing, velocity; the Rate by name (issue #437)
            return a.param == engine::ArpMidiEffect::division ? Fmt::arp_rate : Fmt::pct;
        case MidiFxType::chord: return a.param == engine::ChorderMidiEffect::strum ? Fmt::ms : Fmt::tilt;
        case MidiFxType::glide: return Fmt::ms; // TIME
        case MidiFxType::offset: return a.param == engine::OffsetMidiEffect::slide ? Fmt::ms : Fmt::st; // ADR 0358
        case MidiFxType::pass_through: return Fmt::st;
        default: return Fmt::plain;
        }
    }
    case ModDomain::track_comp:
    case ModDomain::master:
        if (a.domain == ModDomain::master && a.slot == engine::master_level_slot) {
            return Fmt::db;
        }
        if (a.domain == ModDomain::master && a.slot == engine::master_limit_slot) {
            return a.param == at(engine::LimitParam::ceiling) ? Fmt::db : Fmt::ms;
        }
        switch (static_cast<engine::CompParam>(a.param)) {
        case engine::CompParam::ratio: return Fmt::ratio;
        case engine::CompParam::attack:
        case engine::CompParam::release: return Fmt::ms;
        default: return Fmt::db;
        }
    case ModDomain::modulator: {
        const auto type = static_cast<ModType>(kind);
        if (a.param >= engine::mod_type_setting_count) { // the GATE's, the same for every type (issue #299)
            return a.param == at(engine::GateSetting::smooth_ms) ? Fmt::ms : Fmt::pct;
        }
        if (type == ModType::lfo) {
            return a.param == at(engine::LfoSetting::free_hz) ? Fmt::hz : Fmt::deg;
        }
        if (type == ModType::note && (a.param == at(engine::NoteSetting::low) || a.param == at(engine::NoteSetting::high))) {
            return Fmt::plain;
        }
        const auto* spec = engine::modulator_setting_mod_spec(type, a.param);
        return spec != nullptr && spec->curve == engine::ModCurve::log ? Fmt::ms : Fmt::pct; // times / 0..1
    }
    }
    return Fmt::plain;
}

// A LO-FI band knob's corner in Hz (0225: LOW-PASS 20 kHz x 20^-v, HIGH-PASS 20 Hz x 50^v).
float lofi_hz(Fmt f, float v) noexcept
{
    const float c = std::clamp(v, 0.0f, 1.0f);
    return f == Fmt::lofi_lp ? engine::LofiEffect::low_pass_hz(c) : engine::LofiEffect::high_pass_hz(c);
}

std::string format(Fmt f, float v)
{
    char b[32];
    const double d = static_cast<double>(v);
    switch (f) {
    case Fmt::db:
        if (!std::isfinite(v) || v <= -60.0f) {
            return "-INF";
        }
        std::snprintf(b, sizeof b, v > 0.05f ? "+%.1f DB" : "%.1f DB", d);
        break;
    case Fmt::gate_db: std::snprintf(b, sizeof b, "%.1f DB", d); break; // -80 is a value, not -INF
    case Fmt::chop_rate: return engine::ChopEffect::rate_name(static_cast<int>(std::lround(d)));
    case Fmt::chop_pattern: return engine::ChopEffect::pattern_name(static_cast<int>(std::lround(d)));
    case Fmt::arp_rate: return engine::ArpMidiEffect::division_name(static_cast<int>(std::lround(d)), 0);
    case Fmt::speech_words: {
        static constexpr std::array<const char*, engine::speech_words_count> words{"SYLLABLES", "PHRASE", "PHRASE LOOP"};
        return words[static_cast<std::size_t>(engine::speech_words_of_unit(v))];
    }
    case Fmt::speech_direction: return engine::speech_reverse_of_unit(v) ? "REV" : "FWD";
    case Fmt::hz:
        if (v >= 10000.0f) {
            std::snprintf(b, sizeof b, "%.1fK HZ", d / 1000.0);
        } else if (v >= 1000.0f) {
            std::snprintf(b, sizeof b, "%.2fK HZ", d / 1000.0);
        } else if (v >= 100.0f) {
            std::snprintf(b, sizeof b, "%.0f HZ", d);
        } else if (v >= 10.0f) {
            std::snprintf(b, sizeof b, "%.1f HZ", d);
        } else {
            std::snprintf(b, sizeof b, "%.2f HZ", d);
        }
        break;
    case Fmt::tone: return format(Fmt::hz, 500.0f * std::pow(40.0f, std::clamp(v, 0.0f, 1.0f)));
    case Fmt::lofi_lp:
    case Fmt::lofi_hp: return v <= 0.0f ? std::string("OPEN") : format(Fmt::hz, lofi_hz(f, v));
    case Fmt::delay_hp: return v <= engine::DelayEffect::min_hz * 1.001f ? std::string("OFF") : format(Fmt::hz, v);
    case Fmt::delay_lp: return v >= engine::DelayEffect::max_hz * 0.999f ? std::string("OFF") : format(Fmt::hz, v);
    case Fmt::eq_cut: return engine::EqEffect::cut_on(v) ? format(Fmt::hz, v) : std::string("OFF");
    case Fmt::comp_hpf: return engine::CompEffect::hpf_on(v) ? format(Fmt::hz, v) : std::string("OFF");
    case Fmt::q: std::snprintf(b, sizeof b, "Q %.2f", d); break;
    case Fmt::seconds: return format(Fmt::ms, v * 1000.0f);
    case Fmt::ms:
        if (v >= 1000.0f) {
            std::snprintf(b, sizeof b, "%.2f S", d / 1000.0);
        } else if (v >= 10.0f) {
            std::snprintf(b, sizeof b, "%.0f MS", d);
        } else {
            std::snprintf(b, sizeof b, "%.1f MS", d);
        }
        break;
    case Fmt::pct: std::snprintf(b, sizeof b, "%d%%", static_cast<int>(std::lround(d * 100.0))); break;
    case Fmt::pan: {
        const int p = static_cast<int>(std::lround(d * 100.0));
        if (p == 0) {
            return "C";
        }
        std::snprintf(b, sizeof b, p < 0 ? "L%d" : "R%d", std::abs(p));
        break;
    }
    case Fmt::oct: std::snprintf(b, sizeof b, "%+.1f OCT", d); break;
    case Fmt::st: std::snprintf(b, sizeof b, "%+d ST", static_cast<int>(std::lround(d))); break;
    case Fmt::deg: std::snprintf(b, sizeof b, "%.0f DEG", d); break;
    case Fmt::ratio: std::snprintf(b, sizeof b, "%.1f:1", d); break;
    case Fmt::bits: std::snprintf(b, sizeof b, "%d BIT", static_cast<int>(std::lround(d))); break;
    case Fmt::times: std::snprintf(b, sizeof b, "%.1fX", d); break;
    case Fmt::vari: std::snprintf(b, sizeof b, "%.2fX", d); break;
    case Fmt::tilt: std::snprintf(b, sizeof b, "%+.2f", d); break;
    case Fmt::plain: std::snprintf(b, sizeof b, std::abs(v) >= 10.0f ? "%.0f" : "%.2f", d); break;
    }
    return b;
}

// Issue #301: a synced length (the LFO's division, STEP's length, RANDOM's
// division).
bool is_length(const ModAddress& a, std::uint8_t kind) noexcept
{
    return a.domain == ModDomain::modulator && a.param < engine::mod_setting_count &&
           a.param == engine::modulator_length_setting(static_cast<ModType>(kind));
}

// The length at `unit` (0..1 along the list), the nearest entry.
std::string length_at(const ModAddress& a, std::uint8_t kind, float unit, const engine::ModulatorSettings* settings)
{
    const auto type = static_cast<ModType>(kind);
    const auto index = std::lround(engine::mod_display_value(a, kind, std::clamp(unit, 0.0f, 1.0f)));
    return mod_length_text(settings != nullptr && settings->type == type ? *settings
                                                                         : engine::default_modulator_settings(type),
                           static_cast<int>(index));
}

// The readout's entry, else the context's: where a SEL target acts.
ModAddress resolved_of(const engine::ModAssignment& a, const ModTargetContext& c)
{
    ModAddress r = a.target;
    if (a.follow_selected && mod_target_per_track(a.target)) {
        r.track = static_cast<std::uint8_t>(c.selected_track);
    }
    return r;
}

// An LFO's synced Rate while it is FREE, or its FREE Rate while synced (issue
// #301, ADR 0345): why it adds nothing; "" for every other target.
std::string_view idle_rate(const ModAddress& a, std::uint8_t kind, const engine::ModulatorSettings* settings) noexcept
{
    if (a.domain != ModDomain::modulator || static_cast<ModType>(kind) != ModType::lfo || settings == nullptr ||
        settings->type != ModType::lfo) {
        return {};
    }
    const bool free = mod_ctl_setting(ModCtl::lfo_rate, *settings) == at(engine::LfoSetting::free_hz);
    if (a.param == at(engine::LfoSetting::division) && free) {
        return "LFO IS FREE";
    }
    return a.param == at(engine::LfoSetting::free_hz) && !free ? "LFO IS SYNCED" : std::string_view{};
}

// Issue #305 (ADR 0348): TREMOLO's and AUTOPAN's FREE Rate and Phase, which
// do nothing while the Rate is on MOD; the ARP's Gate and Swing (issue #306).
bool rate_mod_idles(const ModAddress& a, std::uint8_t kind) noexcept
{
    if (a.domain == ModDomain::midi_fx) {
        using A = engine::ArpMidiEffect;
        return static_cast<engine::MidiFxType>(kind) == engine::MidiFxType::arp &&
               (a.param == A::gate || a.param == A::swing);
    }
    using T = engine::TremoloEffect; // AUTOPAN's the same indices (track_fx.cpp)
    return a.domain == ModDomain::track_fx && engine::effect_has_rate_source(static_cast<engine::EffectType>(kind)) &&
           (a.param == T::free_hz || a.param == T::stereo_phase);
}

// The n-th assignment of a modulator in bank order.
std::optional<engine::ModAssignment> nth(const ViewModel& model, std::size_t modulator, std::size_t row)
{
    std::size_t k = 0;
    for (const auto& a : model.modulators().list) {
        if (a.modulator == modulator) {
            if (k == row) {
                return a;
            }
            ++k;
        }
    }
    return std::nullopt;
}

} // namespace

// ---------------------------------------------------------------------------
// Names and values

bool mod_target_per_track(const ModAddress& address) noexcept
{
    return engine::mod_domain_layout(address.domain).per_track;
}

std::string mod_target_name(const ModAddress& a, std::uint8_t kind, bool follow_selected)
{
    const bool sel = follow_selected && mod_target_per_track(a);
    switch (a.domain) {
    case ModDomain::sound: {
        const auto n = pick(sound_names, a.param);
        return track_prefix(a, sel) + " " + (n.empty() ? param_number(a.param) : std::string(n));
    }
    case ModDomain::channel: {
        const auto n = pick(channel_names, a.param);
        return track_prefix(a, sel) + " " + (n.empty() ? param_number(a.param) : std::string(n));
    }
    case ModDomain::track_fx:
        return track_prefix(a, sel) + " FX" + std::to_string(a.slot + 1) + " " +
               track_fx_param_name(static_cast<engine::EffectType>(kind), a.param);
    case ModDomain::midi_fx:
        return track_prefix(a, sel) + " MFX" + std::to_string(a.slot + 1) + " " +
               midi_fx_param_name(static_cast<engine::MidiFxType>(kind), a.param);
    case ModDomain::track_comp: {
        const auto n = pick(comp_names, a.param);
        return track_prefix(a, sel) + " COMP " + (n.empty() ? param_number(a.param) : std::string(n));
    }
    case ModDomain::master: {
        if (a.slot == engine::master_level_slot) {
            return "MASTER LEVEL";
        }
        if (a.slot == engine::master_limit_slot) {
            const auto n = pick(limit_names, a.param);
            return "LIMIT " + (n.empty() ? param_number(a.param) : std::string(n));
        }
        const auto n = pick(comp_names, a.param);
        return "MST COMP " + (n.empty() ? param_number(a.param) : std::string(n));
    }
    case ModDomain::modulator:
        return "M" + two(static_cast<unsigned>(a.slot) + 1) + " " + modulator_setting_name(static_cast<ModType>(kind), a.param);
    }
    return {};
}

std::string mod_target_value_text(const ModAddress& address, std::uint8_t kind, float unit,
                                  const engine::ModulatorSettings* settings)
{
    if (engine::mod_target_spec(address, kind) == nullptr || !(unit == unit)) {
        return {};
    }
    if (is_length(address, kind)) {
        return length_at(address, kind, unit, settings);
    }
    const float v = engine::mod_display_value(address, kind, std::clamp(unit, 0.0f, 1.0f));
    if (v != v) {
        return {};
    }
    return format(fmt_of(address, kind), v);
}

// ---------------------------------------------------------------------------
// The range

float mod_offset_normal(float offset) noexcept
{
    return (std::clamp(offset, -1.0f, 1.0f) + 1.0f) * 0.5f;
}

float mod_offset_from_normal(float normal) noexcept
{
    const float d = std::clamp(normal, 0.0f, 1.0f) * 2.0f - 1.0f;
    return static_cast<float>(std::lround(d * 100.0f)) / 100.0f;
}

std::string mod_offset_text(float offset)
{
    const int p = static_cast<int>(std::lround(std::clamp(offset, -1.0f, 1.0f) * 100.0f));
    char b[16];
    std::snprintf(b, sizeof b, p > 0 ? "+%d%%" : "%d%%", p);
    return b;
}

std::string mod_range_percent_text(const engine::ModRange& r)
{
    const int f = static_cast<int>(std::lround(std::clamp(r.from, -1.0f, 1.0f) * 100.0f));
    const int t = static_cast<int>(std::lround(std::clamp(r.to, -1.0f, 1.0f) * 100.0f));
    if (f == 0) {
        return mod_offset_text(r.to);
    }
    char b[32];
    std::snprintf(b, sizeof b, "%+d..%+d%%", f, t);
    return b;
}

namespace {

// A change of `d` in a target's display units, signed.
std::string signed_delta(Fmt f, float d)
{
    char b[32];
    const char* sign = d < 0.0f ? "-" : "+";
    const float m = std::abs(d);
    const double dd = static_cast<double>(d);
    switch (f) {
    case Fmt::db:
    case Fmt::gate_db: std::snprintf(b, sizeof b, "%s%.1f DB", sign, static_cast<double>(m)); break;
    case Fmt::hz:
    case Fmt::tone:
    case Fmt::lofi_lp:
    case Fmt::lofi_hp:
    case Fmt::delay_hp:
    case Fmt::delay_lp:
    case Fmt::eq_cut:
    case Fmt::comp_hpf: return sign + format(Fmt::hz, m); // worked out in Hz by the caller
    case Fmt::seconds: return sign + format(Fmt::ms, m * 1000.0f);
    case Fmt::ms: return sign + format(Fmt::ms, m);
    case Fmt::pct: std::snprintf(b, sizeof b, "%+d%%", static_cast<int>(std::lround(dd * 100.0))); break;
    case Fmt::pan: {
        const int p = static_cast<int>(std::lround(dd * 100.0));
        std::snprintf(b, sizeof b, p < 0 ? "L%d" : "R%d", std::abs(p));
        break;
    }
    case Fmt::oct: std::snprintf(b, sizeof b, "%+.1f OCT", dd); break;
    case Fmt::st: std::snprintf(b, sizeof b, "%+d ST", static_cast<int>(std::lround(dd))); break;
    case Fmt::deg: std::snprintf(b, sizeof b, "%+.0f DEG", dd); break;
    case Fmt::ratio: std::snprintf(b, sizeof b, "%+.1f:1", dd); break;
    case Fmt::bits: std::snprintf(b, sizeof b, "%+d BIT", static_cast<int>(std::lround(dd))); break;
    case Fmt::times: std::snprintf(b, sizeof b, "%+.1fX", dd); break;
    case Fmt::vari: std::snprintf(b, sizeof b, "%+.2fX", dd); break;
    case Fmt::tilt: std::snprintf(b, sizeof b, "%+.2f", dd); break;
    case Fmt::plain: std::snprintf(b, sizeof b, m >= 10.0f ? "%+.0f" : "%+.2f", dd); break;
    case Fmt::q: std::snprintf(b, sizeof b, "%+.2f Q", dd); break;
    case Fmt::chop_rate:
    case Fmt::chop_pattern:
    case Fmt::arp_rate:
    case Fmt::speech_words:
    case Fmt::speech_direction: std::snprintf(b, sizeof b, "%+d", static_cast<int>(std::lround(dd))); break; // not reached
    }
    return b;
}

} // namespace

std::string mod_offset_unit_text(const ModAddress& address, std::uint8_t kind, std::optional<float> base, float offset,
                                 const engine::ModulatorSettings* settings)
{
    const float o = std::clamp(offset, -1.0f, 1.0f);
    if (base && *base == *base && is_length(address, kind)) {
        return length_at(address, kind, std::clamp(*base, 0.0f, 1.0f) + o, settings); // the length it reaches
    }
    if (o == 0.0f) {
        return "0";
    }
    if (!base || !(*base == *base) || engine::mod_target_spec(address, kind) == nullptr) {
        return mod_offset_text(o);
    }
    const float b = std::clamp(*base, 0.0f, 1.0f);
    const float e = std::clamp(b + o, 0.0f, 1.0f);
    const Fmt f = fmt_of(address, kind);
    float v0 = engine::mod_display_value(address, kind, b);
    float v1 = engine::mod_display_value(address, kind, e);
    if (!(v0 == v0) || !(v1 == v1)) {
        return mod_offset_text(o);
    }
    if (v1 == v0) {
        return "0"; // clamped at the end it pushes past: no change
    }
    if (f == Fmt::db && (!std::isfinite(v0) || v0 <= -60.0f || !std::isfinite(v1) || v1 <= -60.0f)) {
        return format(Fmt::db, v1); // from or to -INF: the value it reaches
    }
    if (f == Fmt::tone) {
        v0 = 500.0f * std::pow(40.0f, std::clamp(v0, 0.0f, 1.0f));
        v1 = 500.0f * std::pow(40.0f, std::clamp(v1, 0.0f, 1.0f));
    }
    if (f == Fmt::lofi_lp || f == Fmt::lofi_hp) {
        if (v1 <= 0.0f) {
            return "OPEN"; // back to no filter: the value it reaches
        }
        v0 = lofi_hz(f, v0);
        v1 = lofi_hz(f, v1);
    }
    if (f == Fmt::chop_rate || f == Fmt::chop_pattern || f == Fmt::speech_words || f == Fmt::speech_direction ||
        f == Fmt::arp_rate) {
        return format(f, v1); // a choice: the one it reaches (issue #337)
    }
    if (f == Fmt::comp_hpf && !engine::CompEffect::hpf_on(v1)) {
        return "OFF"; // KEY HPF back at its bottom (issue #257)
    }
    if (f == Fmt::eq_cut && !engine::EqEffect::cut_on(v1)) {
        return "OFF"; // the low cut back at its bottom: the value it reaches (issue #228)
    }
    return signed_delta(f, v1 - v0);
}

std::string mod_range_unit_text(const ModAddress& address, std::uint8_t kind, std::optional<float> base,
                                const engine::ModRange& range, const engine::ModulatorSettings* settings)
{
    return mod_offset_unit_text(address, kind, base, range.from, settings) + " .. " +
           mod_offset_unit_text(address, kind, base, range.to, settings);
}

// ---------------------------------------------------------------------------
// Rows

ModTargetRow mod_target_row(const engine::ModAssignment& a, const engine::ModAssignmentReadout* readout, std::uint8_t kind,
                            const ModTargetContext& context)
{
    ModTargetRow r;
    r.assignment = a;
    r.kind = readout != nullptr ? readout->kind : kind;
    r.per_track = mod_target_per_track(a.target);
    r.name = mod_target_name(a.target, r.kind, a.follow_selected);
    const ModAddress resolved = readout != nullptr ? readout->resolved : resolved_of(a, context);
    switch (a.target.domain) {
    case ModDomain::master: r.stripe = ModStripe::master; break;
    case ModDomain::modulator: r.stripe = ModStripe::modulator; break;
    default: r.stripe = ModStripe::track; break;
    }
    r.track = r.per_track ? resolved.track : 0;
    // Why it adds nothing (ADR 0143, 0147): what the slot holds, the track.
    const auto* spec = engine::mod_target_spec(resolved, r.kind);
    const bool slotted = a.target.domain == ModDomain::track_fx || a.target.domain == ModDomain::midi_fx ||
                         a.target.domain == ModDomain::modulator;
    if (r.per_track && resolved.track >= context.track_count) {
        r.reason = "NO TRACK";
    } else if (slotted && r.kind == 0) {
        r.reason = "EMPTY SLOT";
    } else if (spec == nullptr) {
        r.reason = "CHOICE";
    } else if (const auto idle = idle_rate(a.target, r.kind, context.modulator); !idle.empty()) {
        r.reason = idle;
    } else if (context.rate_mod && rate_mod_idles(a.target, r.kind)) {
        r.reason = "RATE IS MOD";
    } else if (readout != nullptr && !readout->active) {
        r.reason = a.target.domain == ModDomain::sound ? "NO SOUND" : "OFF";
    }
    r.active = r.reason.empty();
    std::optional<float> base;
    const auto* settings = context.modulator;
    const bool length = is_length(resolved, r.kind) && settings != nullptr &&
                        settings->type == static_cast<ModType>(r.kind);
    if (readout != nullptr && readout->active) {
        r.known = true;
        if (r.active) {
            // A synced length (issue #301): the one playing, not where the sum points.
            r.value = length && context.length >= 0 ? mod_length_text(*settings, context.length)
                                                    : mod_target_value_text(resolved, r.kind, readout->value, settings);
        }
        base = readout->base;
    } else if (length) {
        base = engine::mod_to_unit(*spec, settings->values[resolved.param]); // the player's own: lengths from the start
    }
    r.range = mod_range_unit_text(resolved, r.kind, base, mod_range_of(a), settings);
    return r;
}

const engine::ModAssignmentReadout* find_mod_readout(const ViewModel::ModulatorsView& view,
                                                     const engine::ModAssignment& a) noexcept
{
    for (const auto& e : view.readouts) {
        if (e.modulator == a.modulator && e.target == a.target && e.follow_selected == a.follow_selected) {
            return &e;
        }
    }
    return nullptr;
}

std::vector<engine::ModAssignment> mod_assignments_of(const ViewModel::ModulatorsView& view, std::size_t modulator)
{
    std::vector<engine::ModAssignment> out;
    for (const auto& a : view.list) {
        if (a.modulator == modulator) {
            out.push_back(a);
        }
    }
    return out;
}

std::vector<ModTargetRow> mod_target_rows(const ViewModel& model, std::size_t modulator)
{
    const auto& v = model.modulators();
    ModTargetContext c;
    c.track_count = model.mod_track_count();
    c.selected_track = model.mod_selected_track();
    std::vector<ModTargetRow> rows;
    for (const auto& a : v.list) {
        if (a.modulator != modulator) {
            continue;
        }
        const auto* r = find_mod_readout(v, a);
        const std::uint8_t kind = r != nullptr ? r->kind : model.mod_target_kind(resolved_of(a, c));
        const bool setting = a.target.domain == ModDomain::modulator && a.target.slot < engine::modulator_count;
        c.modulator = setting ? &v.settings[a.target.slot] : nullptr;
        c.length = setting ? v.length[a.target.slot] : -1;
        c.rate_mod = false;
        if (rate_mod_idles(a.target, kind)) {
            const auto where = r != nullptr ? r->resolved : resolved_of(a, c);
            if (a.target.domain == ModDomain::midi_fx) {
                const auto chain = model.track_midi_fx(where.track);
                c.rate_mod = where.slot < chain.slots.size() &&
                             midi_fx_rate_mod(chain.slots[where.slot].type, chain.slots[where.slot].params);
            } else {
                const auto& shown = model.track_fx();
                const auto chain = shown.track == where.track ? shown.chain : model.track_fx_of(where.track).chain;
                c.rate_mod = where.slot < chain.slots.size() && track_fx_rate_mod(chain.slots[where.slot]);
            }
        }
        rows.push_back(mod_target_row(a, r, kind, c));
    }
    return rows;
}

// ---------------------------------------------------------------------------
// Writes

namespace {

float whole_percent(float v) noexcept
{
    return static_cast<float>(std::lround(std::clamp(v, -1.0f, 1.0f) * 100.0f)) / 100.0f;
}

} // namespace

bool set_mod_target_range(ViewModel& model, std::size_t modulator, std::size_t row, const engine::ModRange& range)
{
    auto a = nth(model, modulator, row);
    if (!a || !(range.from == range.from) || !(range.to == range.to)) {
        return false;
    }
    const engine::ModRange r{whole_percent(range.from), whole_percent(range.to)};
    if (r.from == 0.0f && r.to == 0.0f) {
        return false; // the bin removes, not the slider
    }
    if (mod_range_of(*a) == r) {
        return true;
    }
    set_mod_range(*a, r);
    return model.assign_modulation(*a);
}

bool set_mod_target_end(ViewModel& model, std::size_t modulator, std::size_t row, ModHandle handle, float offset)
{
    const auto a = nth(model, modulator, row);
    if (!a) {
        return false;
    }
    auto r = mod_range_of(*a);
    (handle == ModHandle::from ? r.from : r.to) = offset;
    return set_mod_target_range(model, modulator, row, r);
}

bool toggle_mod_target_sel(ViewModel& model, std::size_t modulator, std::size_t row)
{
    const auto a = nth(model, modulator, row);
    if (!a || !mod_target_per_track(a->target)) {
        return false;
    }
    auto b = *a;
    b.follow_selected = !a->follow_selected;
    for (const auto& e : model.modulators().list) {
        if (e.modulator == b.modulator && e.target == b.target && e.follow_selected == b.follow_selected) {
            return false; // that one is there already
        }
    }
    // One undo step for the swap (issue #454).
    SetHistory::Transaction step(model.history(),
                                 mod_slot_name(modulator) + (b.follow_selected ? " TARGET SEL" : " TARGET TRACK"),
                                 UndoScope::of_modulators());
    if (model.assign_modulation(b)) {
        return model.remove_modulation(a->modulator, a->target, a->follow_selected);
    }
    // The bank is full: make room first, and put the old one back on a refusal.
    if (!model.remove_modulation(a->modulator, a->target, a->follow_selected)) {
        return false;
    }
    if (model.assign_modulation(b)) {
        return true;
    }
    (void)model.assign_modulation(*a);
    return false;
}

bool remove_mod_target(ViewModel& model, std::size_t modulator, std::size_t row)
{
    const auto a = nth(model, modulator, row);
    return a && model.remove_modulation(a->modulator, a->target, a->follow_selected);
}

bool perform_mod_target_value(ViewModel& model, const ModulatorsUi& ui, const ModAction& action, float normal)
{
    if (action.kind != ModAction::Kind::target || !(normal == normal)) {
        return false;
    }
    return set_mod_target_end(model, ui.selected(), action.row, action.handle, mod_offset_from_normal(normal));
}

std::optional<float> mod_target_normal(const ViewModel& model, const ModulatorsUi& ui, const ModAction& action)
{
    if (action.kind != ModAction::Kind::target) {
        return std::nullopt;
    }
    const auto a = nth(model, ui.selected(), action.row);
    if (!a) {
        return std::nullopt;
    }
    return mod_offset_normal(action.handle == ModHandle::from ? a->from : a->to);
}

// ---------------------------------------------------------------------------
// The range slider

int mod_range_x(const Rect& track, float offset) noexcept
{
    if (track.w <= 1) {
        return track.x;
    }
    const float n = mod_offset_normal(offset);
    return track.x + static_cast<int>(std::lround(n * static_cast<float>(track.w - 1)));
}

ModRangeGrab mod_range_grab(const Rect& track, const engine::ModRange& r, int x) noexcept
{
    if (track.empty()) {
        return ModRangeGrab::none;
    }
    const int xf = mod_range_x(track, r.from);
    const int xt = mod_range_x(track, r.to);
    const int df = std::abs(x - xf);
    const int dt = std::abs(x - xt);
    const auto nearer = [&] {
        if (df != dt) {
            return df < dt ? ModRangeGrab::from : ModRangeGrab::to;
        }
        if (xf == xt) {
            return x < xf ? ModRangeGrab::from : ModRangeGrab::to; // on one place: TO right, FROM left
        }
        return ModRangeGrab::to; // half way: TO
    };
    if (std::min(df, dt) <= mod_targets::grab_px) {
        return nearer();
    }
    if (x > std::min(xf, xt) && x < std::max(xf, xt)) {
        return ModRangeGrab::both;
    }
    return nearer();
}

engine::ModRange mod_range_drag(const Rect& track, const engine::ModRange& start, ModRangeGrab grab, int dx,
                                bool fine) noexcept
{
    if (track.w <= 1 || grab == ModRangeGrab::none) {
        return start;
    }
    // The track's width is 200%: an offset of dx px.
    float d = static_cast<float>(dx) * 2.0f / static_cast<float>(track.w - 1);
    if (fine) {
        d *= 0.25f;
    }
    d = static_cast<float>(std::lround(d * 100.0f)) / 100.0f;
    engine::ModRange r{whole_percent(start.from), whole_percent(start.to)};
    switch (grab) {
    case ModRangeGrab::from: r.from = whole_percent(r.from + d); break;
    case ModRangeGrab::to: r.to = whole_percent(r.to + d); break;
    case ModRangeGrab::both: {
        const float lo = std::min(r.from, r.to);
        const float hi = std::max(r.from, r.to);
        d = std::clamp(d, -1.0f - lo, 1.0f - hi); // the width kept
        r.from = whole_percent(r.from + d);
        r.to = whole_percent(r.to + d);
        break;
    }
    case ModRangeGrab::none: break;
    }
    return r;
}

Rect mod_range_handle_rect(const Rect& track, const Rect& zone, float offset) noexcept
{
    if (track.empty() || zone.empty()) {
        return {};
    }
    const int x = mod_range_x(track, offset);
    const int l = std::max(zone.x, x - mod_targets::grab_px);
    const int r = std::min(zone.right(), x + mod_targets::grab_px + 1);
    return {l, zone.y, std::max(0, r - l), zone.h};
}

ModRangeHalves mod_range_learn_halves(const Rect& track, const Rect& zone, const engine::ModRange& r) noexcept
{
    ModRangeHalves h;
    if (track.empty() || zone.empty()) {
        return h;
    }
    const int xf = mod_range_x(track, r.from);
    const int xt = mod_range_x(track, r.to);
    // Split half way between them (round up: on one place, FROM gets the left).
    const int split = std::clamp((xf + xt + 1) / 2, zone.x, zone.right());
    const Rect left{zone.x, zone.y, split - zone.x, zone.h};
    const Rect right{split, zone.y, zone.right() - split, zone.h};
    if (xf <= xt) {
        h.from = left;
        h.to = right;
    } else {
        h.from = right;
        h.to = left;
    }
    return h;
}

// ---------------------------------------------------------------------------
// Layout

ModTargetListLayout layout_mod_target_list(const Rect& area)
{
    using namespace mod_targets;
    ModTargetListLayout L;
    L.area = area;
    if (area.empty()) {
        return L;
    }
    L.head = {area.x, area.y, area.w, std::min(head_h, area.h)};
    L.pager = {area.right() - std::min(pager_w, area.w / 2), area.y, std::min(pager_w, area.w / 2), L.head.h};
    const int body = area.h - L.head.h;
    L.fit = body > 0 ? std::min(static_cast<std::size_t>(body / row_h), max_rows) : 0;
    for (std::size_t i = 0; i < L.fit; ++i) {
        L.row[i] = {area.x, L.head.bottom() + static_cast<int>(i) * row_h, area.w, row_h};
    }
    return L;
}

ModTargetRowLayout layout_mod_target_row(const Rect& row, bool sel)
{
    using namespace mod_targets;
    ModTargetRowLayout L;
    if (row.empty()) {
        return L;
    }
    const int y = row.y + 1;
    const int h = row.h - 2; // a 1 px line between rows
    L.stripe = {row.x, y, stripe_w, h};
    int x = row.right();
    L.bin = {x - toggle_w, y, toggle_w, h};
    x = L.bin.x - gap;
    if (sel) {
        L.sel = {x - toggle_w, y, toggle_w, h};
        x = L.sel.x - gap;
    }
    const int sx = L.stripe.right() + 4;
    L.slider = {sx, y, std::max(0, x - sx - 2), h};
    L.text = {L.slider.x, y, L.slider.w, std::min(text_h, h)};
    L.bar = {L.slider.x, L.text.bottom() + 2, L.slider.w, std::max(0, L.slider.bottom() - L.text.bottom() - 4)};
    // The track, the handles' half width in from each side (an end at -100%
    // or +100% stays whole), the current value right of it.
    const int vw = std::min(value_w, L.bar.w / 3);
    L.value = {L.bar.right() - vw, L.bar.y, vw, L.bar.h};
    const int inset = handle_w / 2 + 1;
    const int tw = std::max(0, L.bar.w - vw - 2 * inset - 4);
    const int th = std::min(track_h, L.bar.h);
    L.track = {L.bar.x + inset, L.bar.y + (L.bar.h - th) / 2, tw, th};
    L.check = L.bin;
    L.cross = sel ? L.sel : Rect{L.bin.x - gap - toggle_w, y, toggle_w, h};
    return L;
}

ModRowZone mod_target_row_zone(const ModTargetRowLayout& r, bool armed, int x, int y) noexcept
{
    if (armed) {
        if (hit(r.check, x, y)) {
            return ModRowZone::check;
        }
        if (hit(r.cross, x, y)) {
            return ModRowZone::cross;
        }
    }
    if (hit(r.bin, x, y)) {
        return ModRowZone::bin;
    }
    if (!r.sel.empty() && hit(r.sel, x, y)) {
        return ModRowZone::sel;
    }
    if (hit(r.slider, x, y) || hit(r.stripe, x, y)) {
        return ModRowZone::slider;
    }
    return ModRowZone::none;
}

bool mod_target_sel_shown(BottomHeight height, const ModTargetRow& row) noexcept
{
    return height == BottomHeight::grown && row.per_track;
}

std::string mod_target_pager_text(std::size_t first, std::size_t fit, std::size_t count)
{
    if (fit == 0 || count <= fit) {
        return {};
    }
    const std::size_t last = std::min(first + fit, count);
    return std::to_string(first + 1) + "-" + std::to_string(last) + " OF " + std::to_string(count);
}

void ModTargetBin::arm(std::size_t row, double now_ms) noexcept
{
    del_.reset();
    del_.tap_bin(now_ms);
    row_ = row;
}

bool ModTargetBin::confirm(std::size_t row, double now_ms) noexcept
{
    if (!armed() || row != row_) {
        return false;
    }
    const bool deleted = del_.tap_confirm(now_ms);
    del_.reset();
    return deleted;
}

// ---------------------------------------------------------------------------
// Debug

void demo_mod_readouts(ViewModel::ModulatorsView& view, const std::function<std::uint8_t(const ModAddress&)>& kind,
                       std::size_t selected_track, const DemoModBase& base_of)
{
    view.readouts.clear();
    for (const auto& a : view.list) {
        engine::ModAssignmentReadout e;
        e.target = a.target;
        e.resolved = a.target;
        if (a.follow_selected && mod_target_per_track(a.target)) {
            e.resolved.track = static_cast<std::uint8_t>(selected_track);
        }
        e.modulator = a.modulator;
        e.follow_selected = a.follow_selected;
        e.from = a.from;
        e.to = a.to;
        e.kind = kind ? kind(e.resolved) : std::uint8_t{0};
        const bool slot_empty = (a.target.domain == ModDomain::track_fx || a.target.domain == ModDomain::midi_fx ||
                                 a.target.domain == ModDomain::modulator) &&
                                e.kind == 0;
        e.active = !slot_empty && engine::mod_target_spec(e.resolved, e.kind) != nullptr;
        if (!e.active) {
            view.readouts.push_back(e);
            continue;
        }
        // A base from the address (stable), the modulator's output added.
        const unsigned h = static_cast<unsigned>(a.target.domain) * 37u + a.target.track * 11u + a.target.slot * 5u +
                           a.target.param * 3u;
        e.base = 0.25f + static_cast<float>(h % 50u) / 100.0f;
        if (is_length(e.resolved, e.kind) && e.resolved.slot < engine::modulator_count) { // issue #301: its own length
            e.base = engine::mod_to_unit(*engine::mod_target_spec(e.resolved, e.kind),
                                         view.settings[e.resolved.slot].values[e.resolved.param]);
        } else if (base_of) {
            if (const auto b = base_of(e.resolved, e.kind)) {
                e.base = std::clamp(*b, 0.0f, 1.0f);
            }
        }
        const bool on = a.modulator < engine::modulator_count && view.sounding[a.modulator];
        const float out = a.modulator < engine::modulator_count ? view.output[a.modulator] : 0.0f;
        e.contribution = on ? engine::mod_contribution(a.from, a.to, out) : 0.0f;
        e.value = std::clamp(e.base + e.contribution, 0.0f, 1.0f);
        const float lo = e.base + std::min(a.from, a.to);
        const float hi = e.base + std::max(a.from, a.to);
        e.lo = std::clamp(lo, 0.0f, 1.0f);
        e.hi = std::clamp(hi, 0.0f, 1.0f);
        e.lo_clipped = lo < 0.0f;
        e.hi_clipped = hi > 1.0f;
        view.readouts.push_back(e);
    }
    // Several on one target add, then clamp (0064).
    for (auto& e : view.readouts) {
        if (!e.active) {
            continue;
        }
        float sum = 0.0f;
        for (const auto& o : view.readouts) {
            if (o.active && o.resolved == e.resolved) {
                sum += o.contribution;
            }
        }
        e.value = std::clamp(e.base + sum, 0.0f, 1.0f);
        if (is_length(e.resolved, e.kind) && e.resolved.slot < engine::modulator_count) {
            view.length[e.resolved.slot] =
                static_cast<int>(std::lround(engine::mod_display_value(e.resolved, e.kind, e.value)));
        }
    }
}

} // namespace pun::ui
