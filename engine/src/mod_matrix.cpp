// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The modulation matrix (issue #108; see mod_matrix.hpp).

#include <pun/engine/mod_matrix.hpp>

#include <pun/engine/amp_envelope.hpp>

#include <algorithm>
#include <bit>
#include <cmath>

namespace pun::engine {

namespace {

[[nodiscard]] bool valid_type(ModType type) noexcept
{
    return static_cast<std::uint8_t>(type) <= static_cast<std::uint8_t>(ModType::scene);
}

// The types that run so far (the others put out 0 until their issue).
[[nodiscard]] bool runs(ModType type) noexcept
{
    return type == ModType::macro || type == ModType::lfo || type == ModType::env || type == ModType::note ||
           type == ModType::random || type == ModType::step || type == ModType::scene;
}

[[nodiscard]] constexpr std::size_t at(SceneModSetting s) noexcept
{
    return static_cast<std::size_t>(s);
}

[[nodiscard]] constexpr std::size_t at(LfoSetting s) noexcept
{
    return static_cast<std::size_t>(s);
}

[[nodiscard]] constexpr std::size_t at(EnvSetting s) noexcept
{
    return static_cast<std::size_t>(s);
}

[[nodiscard]] constexpr std::size_t at(NoteSetting s) noexcept
{
    return static_cast<std::size_t>(s);
}

[[nodiscard]] constexpr std::size_t at(RandomSetting s) noexcept
{
    return static_cast<std::size_t>(s);
}

[[nodiscard]] constexpr std::size_t at(StepSetting s) noexcept
{
    return static_cast<std::size_t>(s);
}

[[nodiscard]] constexpr std::size_t at(GateSetting s) noexcept
{
    return static_cast<std::size_t>(s);
}

// The value a zone gives.
[[nodiscard]] float gate_value(GateZone zone, float v, const std::array<float, mod_setting_count>& s) noexcept
{
    switch (zone) {
    case GateZone::low: return s[at(GateSetting::low_to)];
    case GateZone::high: return s[at(GateSetting::high_to)];
    case GateZone::pass: break;
    }
    return v;
}

[[nodiscard]] double ms_to_frames(float ms, double sample_rate) noexcept
{
    return std::round(static_cast<double>(ms) * 0.001 * sample_rate);
}

// A whole-number choice 0..count-1.
[[nodiscard]] float choice(float v, float count) noexcept
{
    return std::clamp(std::round(v), 0.0f, count - 1.0f);
}

[[nodiscard]] std::size_t index_of(float v) noexcept
{
    return v > 0.0f ? static_cast<std::size_t>(v) : 0;
}

// splitmix64: a well-mixed 64-bit value from a 64-bit key.
[[nodiscard]] std::uint64_t mix(std::uint64_t x) noexcept
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

constexpr double two_pi = 6.283185307179586476925286766559;

} // namespace

double lfo_cycle_beats(std::size_t division, LfoFeel feel, std::uint32_t beats_per_bar) noexcept
{
    // 1/32, 1/16, 1/8, 1/4, 1/2 in beats; then 1, 2, 4, 8 bars.
    constexpr std::array<double, lfo_division_count> table{0.125, 0.25, 0.5, 1.0, 2.0, -1.0, -2.0, -4.0, -8.0};
    const double d = table[std::min(division, lfo_division_count - 1)];
    const double beats = d > 0.0 ? d : -d * static_cast<double>(beats_per_bar > 0 ? beats_per_bar : 4u);
    switch (feel) {
    case LfoFeel::triplet: return beats * (2.0 / 3.0);
    case LfoFeel::dotted: return beats * 1.5;
    case LfoFeel::straight: break;
    }
    return beats;
}

float lfo_value(LfoShape shape, double position, std::uint32_t seed) noexcept
{
    // A position a rounding error off a whole cycle is on it (a restart's
    // first sub-block reads 0, not 0.999...).
    const double whole = std::round(position);
    if (std::abs(position - whole) < 1e-9) {
        position = whole;
    }
    const double cycle = std::floor(position);
    const double x = position - cycle; // 0..1
    switch (shape) {
    case LfoShape::sine: return static_cast<float>(0.5 + 0.5 * std::sin(two_pi * x));
    case LfoShape::triangle:
        return static_cast<float>(x < 0.25 ? 0.5 + 2.0 * x : x < 0.75 ? 1.5 - 2.0 * x : 2.0 * x - 1.5);
    case LfoShape::saw: return static_cast<float>(x);
    case LfoShape::square: return x < 0.5 ? 1.0f : 0.0f;
    case LfoShape::sample_hold: {
        const auto n = static_cast<std::uint64_t>(static_cast<std::int64_t>(cycle));
        const std::uint64_t h = mix((static_cast<std::uint64_t>(seed) << 40) ^ mix(n));
        return static_cast<float>(static_cast<double>(h >> 40) / 16777216.0); // 24 bits: 0..1
    }
    }
    return 0.0f;
}

double env_grid_beats(EnvGrid division, std::uint32_t beats_per_bar) noexcept
{
    switch (division) {
    case EnvGrid::quarter: return 1.0;
    case EnvGrid::half: return 2.0;
    case EnvGrid::bar: break;
    }
    return static_cast<double>(beats_per_bar > 0 ? beats_per_bar : 4u);
}

double random_grid_beats(std::size_t division, std::uint32_t beats_per_bar) noexcept
{
    constexpr std::array<double, random_division_count - 1> table{0.25, 0.5, 1.0, 2.0};
    if (division < table.size()) {
        return table[division];
    }
    return static_cast<double>(beats_per_bar > 0 ? beats_per_bar : 4u);
}

float random_value(std::uint32_t seed, std::size_t modulator, std::int64_t k) noexcept
{
    const std::uint64_t key = (static_cast<std::uint64_t>(seed) << 8) | (modulator & 0xFFu);
    const std::uint64_t h = mix(mix(key) ^ mix(static_cast<std::uint64_t>(k)));
    return static_cast<float>(static_cast<double>(h >> 40) / 16777216.0); // 24 bits: 0..1
}

double step_length_beats(std::size_t length, LfoFeel feel, std::uint32_t beats_per_bar) noexcept
{
    const double beats = random_grid_beats(length, beats_per_bar); // the same five lengths
    switch (feel) {
    case LfoFeel::triplet: return beats * (2.0 / 3.0);
    case LfoFeel::dotted: return beats * 1.5;
    case LfoFeel::straight: break;
    }
    return beats;
}

float note_window(float x, float low, float high) noexcept
{
    if (low == high) {
        return x >= low ? 1.0f : 0.0f;
    }
    return std::clamp((x - low) / (high - low), 0.0f, 1.0f);
}

GateZone gate_zone(float v, float low, float high) noexcept
{
    if (low >= high) { // no middle; LOW above HIGH reads as HIGH = LOW
        return v >= low ? GateZone::high : GateZone::low;
    }
    return v < low ? GateZone::low : v > high ? GateZone::high : GateZone::pass;
}

ModulatorSettings modulator_settings_as(const ModulatorSettings& now, ModType type) noexcept
{
    ModulatorSettings s = default_modulator_settings(type);
    if (now.type != ModType::none) {
        s.on = now.on;
        std::copy(now.values.begin() + mod_type_setting_count, now.values.end(),
                  s.values.begin() + mod_type_setting_count);
    }
    return s;
}

ModulatorSettings default_modulator_settings(ModType type) noexcept
{
    ModulatorSettings s; // the gate at its defaults
    s.type = type;
    if (type == ModType::macro) {
        s.values[static_cast<std::size_t>(MacroSetting::value)] = 0.0f;
        s.values[static_cast<std::size_t>(MacroSetting::smoothing_ms)] = macro_default_smoothing_ms;
        // Issue #441: A KNOB, B NONE, no INV (all 0); AxB once B is picked.
        s.values[static_cast<std::size_t>(MacroSetting::op)] = static_cast<float>(macro_default_op);
    }
    if (type == ModType::lfo) {
        s.values[at(LfoSetting::division)] = static_cast<float>(lfo_default_division);
        s.values[at(LfoSetting::free_hz)] = lfo_default_hz;
        // SINE, synced, straight, phase 0, FREE, track 0: all 0.
    }
    if (type == ModType::env) {
        s.values[at(EnvSetting::attack_ms)] = env_default_attack_ms;
        s.values[at(EnvSetting::decay_ms)] = env_default_decay_ms;
        s.values[at(EnvSetting::sustain)] = env_default_sustain;
        s.values[at(EnvSetting::release_ms)] = env_default_release_ms;
        // ADSR, NOTE, 1/4, velocity 0, track 0: all 0.
    }
    if (type == ModType::note) {
        s.values[at(NoteSetting::high)] = note_window_max;
        // VELOCITY, low 0, glide 0, HOLD, track 0: all 0.
    }
    if (type == ModType::random) {
        s.values[at(RandomSetting::trigger)] = static_cast<float>(RandomTrigger::grid);
        s.values[at(RandomSetting::division)] = static_cast<float>(random_default_division);
        // seed 0, smoothing 0, track 0: all 0.
    }
    if (type == ModType::step) {
        s.values[at(StepSetting::count)] = static_cast<float>(step_default_count);
        s.values[at(StepSetting::length)] = static_cast<float>(step_default_length);
        // glide 0 (hard steps), FREE, every step 0 (nothing until tapped).
    }
    return s;
}

namespace {

[[nodiscard]] constexpr std::size_t at(MacroSetting s) noexcept
{
    return static_cast<std::size_t>(s);
}

// A BI signal x (-1..1) of an output v (0..1), or a UNI one (v).
[[nodiscard]] float signal_of(float v, bool bi) noexcept
{
    return bi ? 2.0f * v - 1.0f : v;
}

[[nodiscard]] float inverted(float x, bool bi) noexcept
{
    return bi ? -x : 1.0f - x;
}

} // namespace

MacroInput macro_input_a(const std::array<float, mod_setting_count>& values, std::size_t self) noexcept
{
    const auto a = static_cast<std::size_t>(std::clamp(std::round(values[at(MacroSetting::a)]), 0.0f, 16.0f));
    if (a == 0 || a - 1 == self) {
        return {MacroInput::Kind::knob, 0};
    }
    return {MacroInput::Kind::modulator, a - 1};
}

MacroInput macro_input_b(const std::array<float, mod_setting_count>& values, std::size_t self) noexcept
{
    const auto b = static_cast<std::size_t>(std::clamp(std::round(values[at(MacroSetting::b)]), 0.0f, 17.0f));
    if (b == 0 || b - 2 == self) {
        return {};
    }
    if (b == 1) {
        return {MacroInput::Kind::knob, 0};
    }
    return {MacroInput::Kind::modulator, b - 2};
}

float macro_combine(float va, bool a_bi, bool a_inv, bool has_b, float vb, bool b_bi, bool b_inv, MacroOp op,
                    bool& bi) noexcept
{
    if (!has_b) {
        bi = a_bi;
        return a_inv ? 1.0f - va : va; // the mirror in its range, either polarity
    }
    float xa = signal_of(va, a_bi);
    float xb = signal_of(vb, b_bi);
    if (a_inv) {
        xa = inverted(xa, a_bi);
    }
    if (b_inv) {
        xb = inverted(xb, b_bi);
    }
    bi = a_bi || b_bi;
    const float lo = bi ? -1.0f : 0.0f;
    float r = 0.0f;
    switch (op) {
    case MacroOp::add: r = xa + xb; break;
    case MacroOp::sub: r = xa - xb; break;
    case MacroOp::mul: r = xa * xb; break;
    case MacroOp::div:
        if (std::abs(xb) < macro_div_min) {
            r = xa > 0.0f ? 1.0f : (xa < 0.0f ? lo : 0.0f); // the clamp with A's sign
        } else {
            r = xa / xb;
        }
        break;
    case MacroOp::min: r = std::min(xa, xb); break;
    case MacroOp::max: r = std::max(xa, xb); break;
    }
    r = std::clamp(r, lo, 1.0f);
    return bi ? 0.5f * (r + 1.0f) : r;
}

namespace {

[[nodiscard]] bool bipolar_type(ModType type) noexcept
{
    return type == ModType::lfo || type == ModType::random || type == ModType::step;
}

} // namespace

bool mod_output_bipolar(std::span<const ModulatorSettings, modulator_count> bank, std::size_t m) noexcept
{
    if (m >= modulator_count) {
        return false;
    }
    // A MACRO is BI when a modulator it reads (through other MACROs) is: the
    // ones it reaches, each looked at once (a loop of MACROs is UNI).
    std::uint32_t seen = std::uint32_t{1} << m;
    std::uint32_t todo = seen;
    while (todo != 0) {
        const auto i = static_cast<std::size_t>(std::countr_zero(todo));
        todo &= todo - 1;
        const ModulatorSettings& s = bank[i];
        if (s.type != ModType::macro) {
            if (bipolar_type(s.type)) {
                return true;
            }
            continue;
        }
        const std::array<MacroInput, 2> inputs{macro_input_a(s.values, i), macro_input_b(s.values, i)};
        for (const MacroInput in : inputs) {
            if (in.kind == MacroInput::Kind::modulator && ((seen >> in.modulator) & 1u) == 0) {
                seen |= std::uint32_t{1} << in.modulator;
                todo |= std::uint32_t{1} << in.modulator;
            }
        }
    }
    return false;
}

ModRange default_mod_range(std::span<const ModulatorSettings, modulator_count> bank, std::size_t m) noexcept
{
    if (m >= modulator_count) {
        return {};
    }
    if (bank[m].type == ModType::macro && mod_output_bipolar(bank, m)) {
        return default_mod_range(ModType::lfo);
    }
    return default_mod_range(bank[m].type);
}

bool clamp_modulator_setting(ModType type, std::size_t setting, float& value) noexcept
{
    if (setting >= mod_setting_count || value != value) {
        return false;
    }
    if (setting >= mod_type_setting_count) { // the GATE's, whatever the type (issue #298)
        switch (setting) {
        case at(GateSetting::on): value = choice(value, 2.0f); break;
        case at(GateSetting::smooth_ms): value = std::clamp(value, 0.0f, gate_smooth_max_ms); break;
        default: value = std::clamp(value, 0.0f, 1.0f); break;
        }
        return true;
    }
    if (type == ModType::macro) {
        switch (static_cast<MacroSetting>(setting)) {
        case MacroSetting::value: value = std::clamp(value, 0.0f, 1.0f); break;
        case MacroSetting::smoothing_ms: value = std::clamp(value, 0.0f, macro_smoothing_max_ms); break;
        case MacroSetting::a: value = choice(value, macro_a_choices); break; // issue #441
        case MacroSetting::b: value = choice(value, macro_b_choices); break;
        case MacroSetting::a_inv:
        case MacroSetting::b_inv: value = choice(value, 2.0f); break;
        case MacroSetting::op: value = choice(value, static_cast<float>(macro_op_count)); break;
        default: break;
        }
    }
    if (type == ModType::lfo) {
        switch (setting) {
        case at(LfoSetting::shape): value = choice(value, static_cast<float>(lfo_shape_count)); break;
        case at(LfoSetting::rate_mode): value = choice(value, 2.0f); break;
        case at(LfoSetting::division): value = choice(value, static_cast<float>(lfo_division_count)); break;
        case at(LfoSetting::feel): value = choice(value, 3.0f); break;
        case at(LfoSetting::free_hz): value = std::clamp(value, lfo_min_hz, lfo_max_hz); break;
        case at(LfoSetting::phase_deg): value = std::clamp(value, 0.0f, 360.0f); break;
        case at(LfoSetting::retrigger): value = choice(value, 3.0f); break;
        case at(LfoSetting::note_track): value = choice(value, 256.0f); break;
        default: break;
        }
    }
    if (type == ModType::env) {
        switch (setting) {
        case at(EnvSetting::mode): value = choice(value, 2.0f); break;
        case at(EnvSetting::attack_ms):
        case at(EnvSetting::decay_ms):
        case at(EnvSetting::release_ms): value = std::clamp(value, 0.0f, env_max_ms); break;
        case at(EnvSetting::sustain):
        case at(EnvSetting::velocity): value = std::clamp(value, 0.0f, 1.0f); break;
        case at(EnvSetting::trigger): value = choice(value, 2.0f); break;
        case at(EnvSetting::grid_division): value = choice(value, 3.0f); break;
        case at(EnvSetting::note_track): value = choice(value, 256.0f); break;
        default: break;
        }
    }
    if (type == ModType::note) {
        switch (setting) {
        case at(NoteSetting::source): value = choice(value, 4.0f); break;
        case at(NoteSetting::low):
        case at(NoteSetting::high): value = std::clamp(value, 0.0f, note_window_max); break;
        case at(NoteSetting::glide_ms): value = std::clamp(value, 0.0f, note_glide_max_ms); break;
        case at(NoteSetting::release): value = choice(value, 2.0f); break;
        case at(NoteSetting::note_track): value = choice(value, 256.0f); break;
        default: break;
        }
    }
    if (type == ModType::random) {
        switch (setting) {
        case at(RandomSetting::trigger): value = choice(value, 2.0f); break;
        case at(RandomSetting::division): value = choice(value, static_cast<float>(random_division_count)); break;
        case at(RandomSetting::seed): value = choice(value, random_seed_max + 1.0f); break;
        case at(RandomSetting::smoothing_ms): value = std::clamp(value, 0.0f, random_smoothing_max_ms); break;
        case at(RandomSetting::note_track): value = choice(value, 256.0f); break;
        default: break;
        }
    }
    if (type == ModType::step) {
        switch (setting) {
        case at(StepSetting::count): value = choice(value, static_cast<float>(step_count_choices)); break;
        case at(StepSetting::length): value = choice(value, static_cast<float>(step_length_count)); break;
        case at(StepSetting::glide_ms): value = std::clamp(value, 0.0f, step_glide_max_ms); break;
        case at(StepSetting::retrigger): value = choice(value, 2.0f); break;
        case at(StepSetting::feel): value = choice(value, 3.0f); break; // issue #285
        default: value = std::clamp(value, 0.0f, 1.0f); break; // the step values
        }
    }
    if (type == ModType::scene) {
        switch (setting) {
        case at(SceneModSetting::default_value): value = std::clamp(value, 0.0f, 1.0f); break;
        case at(SceneModSetting::smooth_ms): value = std::clamp(value, 0.0f, scene_smooth_max_ms); break;
        default: break;
        }
    }
    return true;
}

const ModSceneValue* ModSceneTable::find(std::size_t m, std::uint32_t scene) const noexcept
{
    if (m >= modulator_count) {
        return nullptr;
    }
    const std::vector<ModSceneValue>& list = values[m];
    const auto it = std::lower_bound(list.begin(), list.end(), scene,
                                     [](const ModSceneValue& v, std::uint32_t id) { return v.scene < id; });
    return it != list.end() && it->scene == scene ? &*it : nullptr;
}

namespace {

// Issue #117: the continuous settings' ranges and curves (the settings' own
// clamp ranges; times log from 1 ms, see modulator_setting_effective).
constexpr ModParamSpec setting_unit_spec{0.0f, 1.0f, ModCurve::linear};
constexpr ModParamSpec macro_smoothing_spec{1.0f, macro_smoothing_max_ms, ModCurve::log};
constexpr ModParamSpec lfo_hz_spec{lfo_min_hz, lfo_max_hz, ModCurve::log};
constexpr ModParamSpec lfo_phase_spec{0.0f, 360.0f, ModCurve::linear};
constexpr ModParamSpec env_time_spec{1.0f, env_max_ms, ModCurve::log};
// Issue #300: the synced lengths, by index.
constexpr ModParamSpec lfo_division_spec{0.0f, static_cast<float>(lfo_division_count - 1), ModCurve::linear};
constexpr ModParamSpec random_division_spec{0.0f, static_cast<float>(random_division_count - 1), ModCurve::linear};
constexpr ModParamSpec step_length_spec{0.0f, static_cast<float>(step_length_count - 1), ModCurve::linear};
constexpr ModParamSpec note_window_spec{0.0f, note_window_max, ModCurve::linear};
constexpr ModParamSpec gate_smooth_spec{1.0f, gate_smooth_max_ms, ModCurve::log};
constexpr ModParamSpec glide_spec{1.0f, 5000.0f, ModCurve::log}; // NOTE, RANDOM, STEP, SCENE (all 5000 ms)
static_assert(note_glide_max_ms == 5000.0f && random_smoothing_max_ms == 5000.0f && step_glide_max_ms == 5000.0f &&
              scene_smooth_max_ms == 5000.0f);

} // namespace

const ModParamSpec* modulator_setting_mod_spec(ModType type, std::size_t setting) noexcept
{
    if (setting >= mod_type_setting_count) { // the GATE's, the same for every type (issue #298)
        if (type == ModType::none || setting >= mod_setting_count || setting == at(GateSetting::on)) {
            return nullptr;
        }
        return setting == at(GateSetting::smooth_ms) ? &gate_smooth_spec : &setting_unit_spec;
    }
    switch (type) {
    case ModType::macro:
        switch (setting) {
        case static_cast<std::size_t>(MacroSetting::value): return &setting_unit_spec;
        case static_cast<std::size_t>(MacroSetting::smoothing_ms): return &macro_smoothing_spec;
        default: return nullptr;
        }
    case ModType::lfo:
        switch (setting) {
        case at(LfoSetting::free_hz): return &lfo_hz_spec;
        case at(LfoSetting::phase_deg): return &lfo_phase_spec;
        case at(LfoSetting::division): return &lfo_division_spec; // issue #300
        default: return nullptr; // shape, rate mode, feel, retrigger, track
        }
    case ModType::env:
        switch (setting) {
        case at(EnvSetting::attack_ms):
        case at(EnvSetting::decay_ms):
        case at(EnvSetting::release_ms): return &env_time_spec;
        case at(EnvSetting::sustain):
        case at(EnvSetting::velocity): return &setting_unit_spec;
        default: return nullptr; // mode, trigger, grid division, track
        }
    case ModType::note:
        switch (setting) {
        case at(NoteSetting::low):
        case at(NoteSetting::high): return &note_window_spec;
        case at(NoteSetting::glide_ms): return &glide_spec;
        default: return nullptr; // source, release, track
        }
    case ModType::random:
        // The seed is a whole number that names a sequence: not a target.
        switch (setting) {
        case at(RandomSetting::smoothing_ms): return &glide_spec;
        case at(RandomSetting::division): return &random_division_spec; // issue #300
        default: return nullptr; // trigger, seed, track
        }
    case ModType::step:
        if (setting == at(StepSetting::glide_ms)) {
            return &glide_spec;
        }
        if (setting >= step_value_setting(0) && setting < step_value_setting(step_max_count)) {
            return &setting_unit_spec;
        }
        if (setting == at(StepSetting::length)) { // issue #300
            return &step_length_spec;
        }
        return nullptr; // count, retrigger, feel
    case ModType::scene: // issue #258 (ADR 0303): both settings
        switch (setting) {
        case at(SceneModSetting::default_value): return &setting_unit_spec;
        case at(SceneModSetting::smooth_ms): return &glide_spec;
        default: return nullptr;
        }
    case ModType::none: return nullptr;
    }
    return nullptr;
}

float modulator_setting_effective(ModType type, std::size_t setting, float base, float sum) noexcept
{
    if (sum == 0.0f) {
        return base;
    }
    const ModParamSpec* spec = modulator_setting_mod_spec(type, setting);
    if (spec == nullptr) {
        return base;
    }
    const float u = std::clamp(mod_to_unit(*spec, base) + sum, 0.0f, 1.0f);
    // A log time that lands on 0 is 0 ms (the setting's own bottom), not 1.
    float v = u <= 0.0f && spec->curve == ModCurve::log ? 0.0f : mod_from_unit(*spec, u);
    (void)clamp_modulator_setting(type, setting, v); // FREE rate: at least 0.01 Hz; a length: the nearest index
    return v;
}

std::size_t ModBank::find(std::size_t m, const ModAddress& target, bool follow_selected) const noexcept
{
    for (std::size_t i = 0; i < count_; ++i) {
        const ModAssignment& a = assignments_[i];
        if (a.modulator == m && a.target == target && a.follow_selected == follow_selected) {
            return i;
        }
    }
    return count_;
}

std::size_t ModBank::targets_of(std::size_t m) const noexcept
{
    std::size_t n = 0;
    for (std::size_t i = 0; i < count_; ++i) {
        n += assignments_[i].modulator == m ? 1 : 0;
    }
    return n;
}

void ModBank::check_master_range() noexcept
{
    const std::span<const ModAssignment> list = assignments();
    old_master_range_ = old_master_range_ && std::any_of(list.begin(), list.end(), [](const ModAssignment& a) {
        return is_master_level(a.target);
    });
}

ModResult ModBank::apply(const ModRequest& request, const ModParamIndex& index) noexcept
{
    const std::size_t m = request.modulator;
    if (m >= modulator_count) {
        return ModResult::invalid;
    }
    switch (request.op) {
    case ModOp::set_modulator: {
        ModulatorSettings s = request.settings;
        if (!valid_type(s.type)) {
            return ModResult::invalid;
        }
        for (std::size_t i = 0; i < mod_setting_count; ++i) {
            if (!clamp_modulator_setting(s.type, i, s.values[i])) {
                return ModResult::invalid;
            }
        }
        changes_ += settings_[m] == s ? 0u : 1u;
        settings_[m] = s;
        return ModResult::ok;
    }
    case ModOp::set_setting: {
        float v = request.value;
        if (!clamp_modulator_setting(settings_[m].type, request.setting, v)) {
            return ModResult::invalid;
        }
        changes_ += settings_[m].values[request.setting] == v ? 0u : 1u;
        settings_[m].values[request.setting] = v;
        return ModResult::ok;
    }
    case ModOp::assign: {
        ModAssignment a = request.assignment;
        a.modulator = static_cast<std::uint8_t>(m);
        if (!index.valid(a.target) || a.from != a.from || a.to != a.to) {
            return ModResult::invalid;
        }
        if (a.target.domain == ModDomain::modulator && a.target.slot == m) {
            return ModResult::invalid; // not its own settings (ADR 0064)
        }
        a.from = std::clamp(a.from, -1.0f, 1.0f);
        a.to = std::clamp(a.to, -1.0f, 1.0f);
        const std::size_t at = find(m, a.target, a.follow_selected);
        if (a.from == 0.0f && a.to == 0.0f) { // ADR 0188: 0 / 0 removes it (none: nothing to do)
            if (at < count_) {
                std::copy(assignments_.begin() + static_cast<std::ptrdiff_t>(at + 1),
                          assignments_.begin() + static_cast<std::ptrdiff_t>(count_),
                          assignments_.begin() + static_cast<std::ptrdiff_t>(at));
                --count_;
                ++changes_;
                check_master_range();
            }
            return ModResult::ok;
        }
        if (at < count_) {
            changes_ += assignments_[at] == a ? 0u : 1u;
            assignments_[at] = a; // a change keeps its place in the table
            return ModResult::ok;
        }
        if (count_ == mod_assignment_capacity) {
            return ModResult::full;
        }
        assignments_[count_++] = a;
        ++changes_;
        return ModResult::ok;
    }
    case ModOp::remove: {
        const std::size_t at = find(m, request.assignment.target, request.assignment.follow_selected);
        if (at == count_) {
            return ModResult::not_found;
        }
        std::copy(assignments_.begin() + static_cast<std::ptrdiff_t>(at + 1),
                  assignments_.begin() + static_cast<std::ptrdiff_t>(count_),
                  assignments_.begin() + static_cast<std::ptrdiff_t>(at));
        --count_;
        ++changes_;
        check_master_range();
        return ModResult::ok;
    }
    case ModOp::clear: {
        const ModulatorSettings cleared = default_modulator_settings(ModType::none);
        bool changed = !(settings_[m] == cleared);
        settings_[m] = cleared;
        std::size_t w = 0;
        for (std::size_t i = 0; i < count_; ++i) {
            if (assignments_[i].modulator != m) {
                assignments_[w++] = assignments_[i];
            }
        }
        changed = changed || w != count_;
        count_ = w;
        changes_ += changed ? 1u : 0u;
        check_master_range();
        return ModResult::ok;
    }
    case ModOp::truncate:
        if (request.count < count_) {
            count_ = request.count;
            ++changes_;
            check_master_range();
        }
        return ModResult::ok;
    case ModOp::master_range:
        changes_ += old_master_range_ == request.old_range ? 0u : 1u;
        old_master_range_ = request.old_range;
        return ModResult::ok;
    }
    return ModResult::invalid;
}

void ModMatrix::init(std::size_t track_count)
{
    index_ = ModParamIndex(track_count);
    slot_of_.assign(index_.size(), std::int16_t{-1});
    pressure_.assign(track_count, 0.0f);
    bend_.assign(track_count, 0.0f);
}

void ModMatrix::prepare(double sample_rate, std::uint32_t max_block_size, const ModBank& bank)
{
    sample_rate_ = sample_rate > 0.0 ? sample_rate : 48000.0;
    stride_ = (static_cast<std::size_t>(max_block_size) + mod_sub_block - 1) / mod_sub_block;
    sums_.assign(stride_ * mod_assignment_capacity, 0.0f);
    outputs_.assign(stride_ * modulator_count, rate_source_none); // issue #302
    std::fill(slot_of_.begin(), slot_of_.end(), std::int16_t{-1});
    slot_count_ = 0;
    bank_ = bank;
    for (std::size_t m = 0; m < modulator_count; ++m) {
        eff_[m] = bank_.modulator(m).values; // no sums yet (issue #117)
        set_sum_[m].fill(0.0f);
    }
    set_mask_ = 0;
    set_pending_ = false;
    set_slot_count_ = 0;
    high_ = 0;
    running_ = false;
    // No grid yet: beat 0 at 120 BPM until the first set_time().
    time_frame_ = 0;
    time_beat_ = 0.0;
    time_after_ = time_slope_ = 2.0 / sample_rate_;
    time_to_next_ = -1.0;
    time_next_beat_ = 0.0;
    beats_per_bar_ = 4;
    time_meter_ = 0.0;
    time_meter_next_ = -1.0;
    beats_per_bar_next_ = 4;
    std::fill(pressure_.begin(), pressure_.end(), 0.0f);
    std::fill(bend_.begin(), bend_.end(), 0.0f);
    frames_ = 0;
    evaluated_ = 0;
    last_span_ = span_before_ = mod_sub_block;
    beats_known_ = 0;
    scene_ = 0; // SCENE (issue #258): no current scene at the start
    for (std::size_t m = 0; m < modulator_count; ++m) {
        settle(m);
    }
    frames_ = 0;
    sub_count_ = 0;
    evaluated_ = 0;
    dirty_ = true;
}

void ModMatrix::settle(std::size_t m) noexcept
{
    const ModulatorSettings& s = bank_.modulator(m);
    State& st = state_[m];
    st = State{};
    st.type = s.type;
    st.sounding = s.on && runs(s.type);
    if (const std::size_t length = modulator_length_setting(s.type); length < mod_setting_count) {
        st.length_next = values(m)[length]; // nothing waits (issue #300)
    }
    st.bi = bipolar_type(s.type); // a MACRO's from its first run (issue #441)
    if (s.type == ModType::macro) {
        const float knob = values(m)[at(MacroSetting::value)];
        st.out = st.target = values(m)[at(MacroSetting::a_inv)] != 0.0f ? 1.0f - knob : knob;
        st.macro_jump = macro_reads(m); // its first result lands at once
    }
    if (s.type == ModType::lfo) {
        // Starts at phase 0 here (FREE) or on the grid's origin (synced).
        st.retrigger = static_cast<LfoRetrigger>(index_of(values(m)[at(LfoSetting::retrigger)]));
    }
    if (s.type == ModType::env) {
        // Silent until its first trigger.
        st.env_trigger = static_cast<EnvTrigger>(index_of(values(m)[at(EnvSetting::trigger)]));
    }
    if (s.type == ModType::note) {
        // No notes held: 0, or AFTERTOUCH's pressure now, without a glide.
        st.note_track = heard_track(values(m)[at(NoteSetting::note_track)]);
        note_retarget(m, 0.0);
        st.note_from = st.note_to;
    }
    if (s.type == ModType::random) {
        // NOTE: the middle until the first note-on. GRID: the value of the
        // grid's period at the first sub-block, without a glide.
        const auto& v = values(m);
        st.rnd_trigger = static_cast<RandomTrigger>(index_of(v[at(RandomSetting::trigger)]));
        st.rnd_division = static_cast<std::uint32_t>(index_of(v[at(RandomSetting::division)]));
        st.rnd_seed = static_cast<std::uint32_t>(index_of(v[at(RandomSetting::seed)]));
        st.rnd_track = heard_track(v[at(RandomSetting::note_track)]);
        st.note_from = st.note_to = 0.5;
        st.rnd_jump = st.rnd_trigger == RandomTrigger::grid;
    }
    if (s.type == ModType::step) {
        // The grid's step at the first sub-block, without a glide; anchored
        // at the grid's origin until a scene launch (SCENE).
        st.stp_retrigger = static_cast<StepRetrigger>(index_of(values(m)[at(StepSetting::retrigger)]));
        st.stp_jump = true;
    }
    if (s.type == ModType::scene) {
        // The current scene's value (or DEFAULT) at once, without a glide.
        st.note_from = st.note_to = scene_target(m);
        st.out = static_cast<float>(std::clamp(st.note_to, 0.0, 1.0));
    }
    // The gate lands on its first value at once (run_gate); until then, the
    // output above as it gates it.
    const auto& v = values(m);
    st.gate_on = s.type != ModType::none && v[at(GateSetting::on)] != 0.0f;
    st.gate.out = gate_value(gate_zone(st.out, v[at(GateSetting::low)], v[at(GateSetting::high)]), st.out, v);
    refresh();
}

void ModMatrix::refresh() noexcept
{
    running_ = false;
    hears_notes_ = false;
    for (const State& x : state_) {
        running_ = running_ || x.type != ModType::none;
        hears_notes_ = hears_notes_ || (x.type == ModType::lfo && x.retrigger == LfoRetrigger::note) ||
                       (x.type == ModType::env && x.env_trigger == EnvTrigger::note) ||
                       x.type == ModType::note ||
                       (x.type == ModType::random && x.rnd_trigger == RandomTrigger::note);
    }
}

void ModMatrix::configure(std::size_t m) noexcept
{
    const ModulatorSettings& s = bank_.modulator(m);
    State& st = state_[m];
    if (s.type != st.type) {
        const bool fresh = st.type == ModType::none;
        const Gate gate = st.gate_now();
        settle(m); // a new type starts at its settings
        if (!fresh) {
            st.gate = gate; // the gate goes on: a zone change glides (issue #298)
        }
        return;
    }
    st.sounding = s.on && runs(s.type);
    if (const bool gate_on = s.type != ModType::none && values(m)[at(GateSetting::on)] != 0.0f; gate_on != st.gate_on) {
        st.gate = st.gate_now(); // turned on: from the output as it is
        st.gate_on = gate_on;
    }
    if (s.type == ModType::lfo) {
        // Rate, shape and phase changes take effect from the next sub-block
        // (FREE keeps its position: no jump in phase). Back to FREE: a
        // synced LFO locks to the grid's origin again.
        const auto retrigger = static_cast<LfoRetrigger>(index_of(values(m)[at(LfoSetting::retrigger)]));
        if (retrigger != st.retrigger) {
            st.retrigger = retrigger;
            if (retrigger == LfoRetrigger::free) {
                st.anchor_beat = 0.0;
            }
            refresh();
        }
        return;
    }
    if (s.type == ModType::env) {
        // Times latch at the next trigger, the sustain is read live. A new
        // trigger source keeps the envelope in progress and starts listening
        // afresh (no notes held; the grid's next boundary).
        const auto trigger = static_cast<EnvTrigger>(index_of(values(m)[at(EnvSetting::trigger)]));
        if (trigger != st.env_trigger) {
            st.env_trigger = trigger;
            st.env_held = {};
            st.env_synced = false;
            refresh();
        }
        return;
    }
    if (s.type == ModType::note) {
        // A new track starts afresh (no notes held, nothing to HOLD). Any
        // change glides to the value it gives, from the next sub-block.
        const std::uint32_t track = heard_track(values(m)[at(NoteSetting::note_track)]);
        if (track != st.note_track) {
            st.note_track = track;
            st.note_count = 0;
            st.note_has_last = false;
        }
        note_retarget(m, 0.0); // from the next sub-block
        return;
    }
    if (s.type == ModType::random) {
        // A new seed, trigger or track starts the count afresh. GRID resyncs
        // at the next sub-block and glides to the value of the period it is
        // in (a new seed or division redraws it). The smoothing latches at
        // the next trigger.
        const auto& v = values(m);
        const auto trigger = static_cast<RandomTrigger>(index_of(v[at(RandomSetting::trigger)]));
        const auto division = static_cast<std::uint32_t>(index_of(v[at(RandomSetting::division)]));
        const auto seed = static_cast<std::uint32_t>(index_of(v[at(RandomSetting::seed)]));
        const std::uint32_t track = heard_track(v[at(RandomSetting::note_track)]);
        if (trigger != st.rnd_trigger || seed != st.rnd_seed || track != st.rnd_track) {
            st.rnd_count = 0;
        }
        if (trigger != st.rnd_trigger || seed != st.rnd_seed || division != st.rnd_division) {
            st.rnd_synced = false;
        }
        const bool listens = trigger != st.rnd_trigger;
        st.rnd_trigger = trigger;
        st.rnd_division = division;
        st.rnd_seed = seed;
        st.rnd_track = track;
        if (listens) {
            refresh();
        }
        return;
    }
    if (s.type == ModType::step) {
        // Any change (a step value, the count, the length, the feel) resyncs at the
        // next sub-block, gliding to the playing step's value if it moved.
        // Back to FREE: locked to the grid's origin again. The glide time
        // latches at the next step.
        const auto retrigger = static_cast<StepRetrigger>(index_of(values(m)[at(StepSetting::retrigger)]));
        if (retrigger != st.stp_retrigger && retrigger == StepRetrigger::free && st.anchor_beat != 0.0) {
            st.anchor_beat = 0.0;
            st.stp_synced = false; // the step number jumps: no boundary to find
        }
        st.stp_retrigger = retrigger;
        st.stp_dirty = true;
        return;
    }
    if (s.type == ModType::scene) {
        return; // a new DEFAULT is glided to from the next sub-block (run); SMOOTH latches at a change
    }
    if (s.type == ModType::macro) {
        if (macro_reads(m)) {
            return; // run() follows the result (issue #441)
        }
        const auto& v = values(m);
        const float knob = v[at(MacroSetting::value)];
        st.bi = false;
        st.macro_jump = false;
        macro_to(m, v[at(MacroSetting::a_inv)] != 0.0f ? 1.0f - knob : knob);
    }
}

void ModMatrix::macro_to(std::size_t m, float target) noexcept
{
    State& st = state_[m];
    if (target == st.target) {
        return;
    }
    st.target = target;
    const double ms = values(m)[at(MacroSetting::smoothing_ms)];
    const auto glide = static_cast<std::uint32_t>(std::llround(ms * 0.001 * sample_rate_));
    if (glide == 0) {
        st.out = target;
        st.left = 0;
        return;
    }
    st.step = (target - st.out) / static_cast<float>(glide);
    st.left = glide;
}

bool ModMatrix::macro_reads(std::size_t m) const noexcept
{
    const auto& v = values(m);
    return macro_input_a(v, m).kind != MacroInput::Kind::knob || macro_input_b(v, m).kind != MacroInput::Kind::none;
}

float ModMatrix::macro_result(std::size_t m, bool& bi) const noexcept
{
    // Issue #441 (ADR 0464): an input earlier in the bank has run this
    // sub-block, a later one is as it was in the one before.
    const auto& v = values(m);
    const float knob = v[at(MacroSetting::value)];
    const auto read = [&](const MacroInput& in, bool& in_bi) noexcept {
        if (in.kind != MacroInput::Kind::modulator) {
            in_bi = false; // KNOB is UNI
            return knob;
        }
        const State& x = state_[in.modulator];
        in_bi = x.bi;
        return x.sounding ? x.output() : (x.bi ? 0.5f : 0.0f); // off or empty: 0 in its range
    };
    const MacroInput a = macro_input_a(v, m);
    const MacroInput b = macro_input_b(v, m);
    bool a_bi = false;
    bool b_bi = false;
    const float va = read(a, a_bi);
    const bool has_b = b.kind != MacroInput::Kind::none;
    const float vb = has_b ? read(b, b_bi) : 0.0f;
    const auto op = static_cast<MacroOp>(std::min(index_of(v[at(MacroSetting::op)]), macro_op_count - 1));
    return macro_combine(va, a_bi, v[at(MacroSetting::a_inv)] != 0.0f, has_b, vb, b_bi,
                         v[at(MacroSetting::b_inv)] != 0.0f, op, bi);
}

double ModMatrix::beat_at(std::uint32_t frame) const noexcept
{
    const double d = static_cast<double>(frame) - static_cast<double>(time_frame_);
    if (time_to_next_ < 0.0 || d <= time_to_next_) {
        return time_beat_ + d * time_slope_;
    }
    return time_next_beat_ + (d - time_to_next_) * time_after_;
}

void ModMatrix::set_time(std::uint32_t frame, const GridState& grid) noexcept
{
    time_frame_ = frame;
    time_beat_ = grid.beat_position;
    beats_per_bar_ = grid.beats_per_bar > 0 ? grid.beats_per_bar : 4u;
    time_after_ = (grid.next_tempo_bpm > 0.0 ? grid.next_tempo_bpm : 120.0) / (60.0 * sample_rate_);
    if (grid.frames_to_next_beat > 0) {
        time_to_next_ = static_cast<double>(grid.frames_to_next_beat);
        time_next_beat_ = static_cast<double>(grid.next_beat);
        time_slope_ = (time_next_beat_ - time_beat_) / time_to_next_;
    } else {
        time_to_next_ = -1.0; // on the boundary: the new tempo from here
        time_slope_ = time_after_;
    }
    // ADR 0327: the meter anchor; a new meter waiting for the next boundary
    // starts there (frames_to_next_beat 0: on it, from here).
    time_meter_ = static_cast<double>(grid.meter_beat);
    const std::uint32_t next_bpb = grid.next_boundary_beats_per_bar();
    if (next_bpb > 0 && next_bpb != grid.beats_per_bar) {
        time_meter_next_ = static_cast<double>(grid.next_beat);
        beats_per_bar_next_ = next_bpb;
    } else {
        time_meter_next_ = -1.0;
    }
}

double ModMatrix::meter_at(double beat) const noexcept
{
    return time_meter_next_ >= 0.0 && beat >= time_meter_next_ - 1e-9 ? time_meter_next_ : time_meter_;
}

std::uint32_t ModMatrix::beats_per_bar_at(double beat) const noexcept
{
    return time_meter_next_ >= 0.0 && beat >= time_meter_next_ - 1e-9 ? beats_per_bar_next_ : beats_per_bar_;
}

void ModMatrix::restart(std::size_t m, std::uint32_t frame) noexcept
{
    State& st = state_[m];
    // FREE's position refers to the next sub-block's first frame; it is
    // where a restart at `frame` has got to by then (frame may be before
    // it: a note inside a sub-block already evaluated).
    const std::uint32_t next = std::min(evaluated_ * mod_sub_block, frames_);
    const double hz = values(m)[at(LfoSetting::free_hz)];
    st.position = (static_cast<double>(next) - static_cast<double>(frame)) * hz / sample_rate_;
    st.anchor_beat = beat_at(frame);
}

double ModMatrix::env_level(std::size_t m, double t) const noexcept
{
    const State& st = state_[m];
    if (!st.env_active) {
        return 0.0;
    }
    t = std::max(t, 0.0);
    if (st.env_released && t >= st.env_release_at) {
        const double r = t - st.env_release_at;
        return r < st.env_release ? st.env_release_level * AmpEnvelope::curve(r / st.env_release) : 0.0;
    }
    if (t < st.env_attack) {
        return st.env_from + (st.env_peak - st.env_from) * (t / st.env_attack);
    }
    // From the peak (or from a louder level a retrigger started at).
    const double top = st.env_attack > 0.0 ? st.env_peak : std::max(st.env_from, st.env_peak);
    const double sustain =
        st.env_ad ? 0.0 : static_cast<double>(values(m)[at(EnvSetting::sustain)]) * st.env_peak;
    const double d = t - st.env_attack;
    if (d < st.env_decay) {
        return sustain + (top - sustain) * AmpEnvelope::curve(d / st.env_decay);
    }
    return sustain;
}

void ModMatrix::env_start(std::size_t m, double after, float velocity) noexcept
{
    State& st = state_[m];
    const auto& v = values(m);
    const double from = env_level(m, st.env_t - after); // retrigger from where it is
    const double amount = v[at(EnvSetting::velocity)];
    const double peak = 1.0 - amount + amount * static_cast<double>(std::clamp(velocity, 0.0f, 1.0f));
    const double attack = ms_to_frames(v[at(EnvSetting::attack_ms)], sample_rate_);
    st.env_from = from;
    st.env_peak = peak;
    // The attack's slope is the full attack's: from a level part way up it
    // takes the rest of the time; from at or above the peak it is skipped.
    st.env_attack = from < peak ? attack * (peak - from) / peak : 0.0;
    st.env_decay = ms_to_frames(v[at(EnvSetting::decay_ms)], sample_rate_);
    st.env_ad = static_cast<EnvMode>(index_of(v[at(EnvSetting::mode)])) == EnvMode::ad;
    st.env_released = false;
    st.env_active = true;
    st.env_t = after;
}

void ModMatrix::env_stop(std::size_t m, double after) noexcept
{
    State& st = state_[m];
    if (!st.env_active || st.env_released || st.env_ad) {
        return; // AD runs its course
    }
    const double at_frame = std::max(st.env_t - after, 0.0);
    st.env_release_level = env_level(m, at_frame);
    st.env_release_at = at_frame;
    st.env_release = ms_to_frames(values(m)[at(EnvSetting::release_ms)], sample_rate_);
    st.env_released = true;
}

void ModMatrix::env_grid(std::size_t m, std::uint32_t start) noexcept
{
    State& st = state_[m];
    const auto& v = values(m);
    // ADR 0327: counted from the meter anchor. A new anchor moves the last
    // sub-block's beat with it, so the new meter's bar line is a boundary.
    const double grid_beat = beat_at(start);
    const double origin = meter_at(grid_beat);
    if (origin != st.env_origin) {
        st.env_beat -= origin - st.env_origin;
        st.env_origin = origin;
    }
    const double half = 0.5 * env_grid_beats(static_cast<EnvGrid>(index_of(v[at(EnvSetting::grid_division)])),
                                             beats_per_bar_at(grid_beat));
    const double beat = grid_beat - origin;
    const auto h = static_cast<std::int64_t>(std::floor(beat / half + 1e-9));
    const bool synced = st.env_synced;
    const std::int64_t was = st.env_half;
    const double prev = st.env_beat;
    st.env_beat = beat;
    st.env_half = h;
    st.env_synced = true;
    if (synced && h == was) {
        return;
    }
    // A boundary crossed since the last sub-block's first frame fires at
    // its frame, found between the two (the tempo is the same across one
    // sub-block's span, or the grid's step at a boundary is sub-frame); the
    // first time, only one right on the sub-block's first frame. A jump of
    // the grid elsewhere (backwards, or more than a span) only resyncs.
    const double boundary = static_cast<double>(h) * half;
    double t = 0.0;
    if (!synced) {
        if (beat - boundary > 1e-6 * half) {
            return;
        }
    } else {
        if (!(beat > prev) || boundary <= prev - 1e-9 * half) {
            return;
        }
        t = std::clamp(st.env_span * (beat - boundary) / (beat - prev), 0.0, st.env_span);
    }
    if (h % 2 == 0) {
        env_start(m, t, 1.0f);
    } else {
        env_stop(m, t); // the gate is half the period
    }
}

void ModMatrix::note(const ModNote& n, std::uint32_t frame) noexcept
{
    if (!hears_notes_) {
        return;
    }
    for (std::size_t m = 0; m < modulator_count; ++m) {
        State& st = state_[m];
        if (st.type == ModType::lfo && n.on && st.retrigger == LfoRetrigger::note &&
            heard_track(values(m)[at(LfoSetting::note_track)]) == n.track) {
            restart(m, frame);
        }
        if (st.type == ModType::env && st.env_trigger == EnvTrigger::note &&
            heard_track(values(m)[at(EnvSetting::note_track)]) == n.track) {
            // Relative to the next sub-block's first frame, where env_t is.
            const std::uint32_t next = std::min(evaluated_ * mod_sub_block, frames_);
            const double after = static_cast<double>(next) - static_cast<double>(frame);
            std::uint64_t& word = st.env_held[(n.pitch >> 6) & 1u];
            const std::uint64_t bit = std::uint64_t{1} << (n.pitch & 63u);
            if (n.on) {
                word |= bit;
                env_start(m, after, n.velocity); // every note-on retriggers
            } else if ((word & bit) != 0) {
                word &= ~bit;
                if (st.env_held[0] == 0 && st.env_held[1] == 0) {
                    env_stop(m, after); // the last held note let go
                }
            }
        }
        if (st.type == ModType::random && n.on && st.rnd_trigger == RandomTrigger::note && st.rnd_track == n.track) {
            const auto k = static_cast<std::int64_t>(st.rnd_count++);
            random_glide(m, after_frame(frame), random_value(st.rnd_seed, m, k));
        }
        if (st.type == ModType::note && st.note_track == n.track) {
            const std::uint8_t pitch = n.pitch & 127u;
            // Out of the held list (a note-on again moves it to the latest).
            std::uint32_t i = 0;
            while (i < st.note_count && st.note_order[i] != pitch) {
                ++i;
            }
            const bool held = i < st.note_count;
            if (held) {
                if (!n.on && st.note_count == 1) {
                    st.note_last_pitch = pitch; // the value HOLD keeps
                    st.note_last_velocity = st.note_velocity[pitch];
                    st.note_has_last = true;
                }
                std::copy(st.note_order.begin() + i + 1, st.note_order.begin() + st.note_count,
                          st.note_order.begin() + i);
                --st.note_count;
            }
            if (n.on) {
                st.note_order[st.note_count++] = pitch;
                st.note_velocity[pitch] = std::clamp(n.velocity, 0.0f, 1.0f);
            } else if (!held) {
                continue; // a note-off for a note not held
            }
            note_retarget(m, after_frame(frame));
        }
    }
}

double ModMatrix::after_frame(std::uint32_t frame) const noexcept
{
    // Relative to the next sub-block's first frame, where the time counters are.
    const std::uint32_t next = std::min(evaluated_ * mod_sub_block, frames_);
    return static_cast<double>(next) - static_cast<double>(frame);
}

double ModMatrix::note_level(std::size_t m, double t) const noexcept
{
    const State& st = state_[m];
    if (t < 0.0) {
        return st.note_from; // the glide starts later
    }
    if (t < st.note_glide) {
        return st.note_from + (st.note_to - st.note_from) * (t / st.note_glide);
    }
    return st.note_to; // landed exactly
}

void ModMatrix::note_retarget(std::size_t m, double after) noexcept
{
    State& st = state_[m];
    const auto& v = values(m);
    const auto source = static_cast<NoteSource>(index_of(v[at(NoteSetting::source)]));
    const bool on_track = st.note_track < pressure_.size();
    double target = 0.0;
    if (source == NoteSource::aftertouch) {
        const float x = on_track ? pressure_[st.note_track] * note_window_max : 0.0f;
        target = note_window(x, v[at(NoteSetting::low)], v[at(NoteSetting::high)]);
    } else {
        bool sounding = false;
        std::uint8_t pitch = 0;
        float velocity = 0.0f;
        if (st.note_count > 0) {
            pitch = st.note_order[st.note_count - 1]; // the latest wins
            velocity = st.note_velocity[pitch];
            sounding = true;
        } else if (st.note_has_last &&
                   static_cast<NoteRelease>(index_of(v[at(NoteSetting::release)])) == NoteRelease::hold) {
            pitch = st.note_last_pitch;
            velocity = st.note_last_velocity;
            sounding = true;
        }
        if (sounding) { // else FALL, or no note yet: 0
            double x = static_cast<double>(pitch);
            if (source == NoteSource::velocity) {
                x = static_cast<double>(velocity) * note_window_max;
            } else if (source == NoteSource::pitch && on_track) {
                x += static_cast<double>(bend_[st.note_track]) * note_bend_semitones;
            }
            target = note_window(static_cast<float>(x), v[at(NoteSetting::low)], v[at(NoteSetting::high)]);
        }
    }
    if (target == st.note_to) {
        return; // already there or on its way
    }
    st.note_from = note_level(m, st.note_t - after);
    st.note_to = target;
    st.note_glide = ms_to_frames(v[at(NoteSetting::glide_ms)], sample_rate_);
    st.note_t = after;
}

void ModMatrix::random_glide(std::size_t m, double after, double target) noexcept
{
    State& st = state_[m];
    st.note_from = note_level(m, st.note_t - after); // from where it is at the trigger
    st.note_to = target;
    st.note_glide = ms_to_frames(values(m)[at(RandomSetting::smoothing_ms)], sample_rate_);
    st.note_t = after;
}

void ModMatrix::random_grid(std::size_t m, std::uint32_t start) noexcept
{
    State& st = state_[m];
    // ADR 0327: counted from the meter anchor (as ENV's GRID).
    const double grid_beat = beat_at(start);
    const double origin = meter_at(grid_beat);
    if (origin != st.rnd_origin) {
        st.rnd_beat -= origin - st.rnd_origin;
        st.rnd_origin = origin;
    }
    bool landed = false; // a modulated division (issue #300)
    double since_line = 0.0;
    if (const auto next = static_cast<std::uint32_t>(index_of(st.length_next)); next != st.rnd_division) {
        const std::uint32_t bpb = beats_per_bar_at(grid_beat);
        landed = land_length(m, grid_beat, origin,
                             std::min(random_grid_beats(st.rnd_division, bpb), random_grid_beats(next, bpb)), since_line);
        if (landed) {
            st.rnd_division = next;
        }
    }
    const double period = random_grid_beats(st.rnd_division, beats_per_bar_at(grid_beat));
    const double beat = grid_beat - origin;
    const auto p = static_cast<std::int64_t>(std::floor(beat / period + 1e-9));
    const bool synced = st.rnd_synced;
    const std::int64_t was = st.rnd_period;
    const double prev = st.rnd_beat;
    st.rnd_beat = beat;
    st.rnd_period = p;
    st.rnd_synced = true;
    if (synced && p == was && !landed) {
        return;
    }
    const double target = random_value(st.rnd_seed, m, p);
    if (st.rnd_jump) {
        st.rnd_jump = false; // the first value lands at once
        st.note_from = st.note_to = target;
        st.note_glide = 0.0;
        st.note_t = 0.0;
        return;
    }
    if (landed) { // from the line; the same value: already there or on its way
        if (target != st.note_to) {
            random_glide(m, since_line, target);
        }
        return;
    }
    // A boundary crossed since the last sub-block's first frame starts the
    // glide at its frame, found between the two (as ENV's GRID, ADR 0138);
    // a resync or a jump of the grid glides from this sub-block.
    const double boundary = static_cast<double>(p) * period;
    double t = 0.0;
    if (synced && beat > prev && boundary > prev - 1e-9 * period) {
        t = std::clamp(st.rnd_span * (beat - boundary) / (beat - prev), 0.0, st.rnd_span);
    }
    random_glide(m, t, target);
}

double ModMatrix::step_value(std::size_t m, std::int64_t period) const noexcept
{
    const auto& v = values(m);
    const auto count = static_cast<std::int64_t>(
        step_count_of_stored(index_of(v[at(StepSetting::count)])));
    const std::int64_t i = ((period % count) + count) % count;
    return v[step_value_setting(static_cast<std::size_t>(i))];
}

void ModMatrix::step_glide(std::size_t m, double after, double target) noexcept
{
    State& st = state_[m];
    st.note_from = note_level(m, st.note_t - after); // from where it is at the step
    st.note_to = target;
    st.note_glide = ms_to_frames(values(m)[at(StepSetting::glide_ms)], sample_rate_);
    st.note_t = after;
}

void ModMatrix::step_grid(std::size_t m, std::uint32_t start) noexcept
{
    State& st = state_[m];
    const auto& v = values(m);
    // ADR 0327: from the later of the anchor (0 for FREE, the last scene
    // launch for SCENE) and the meter anchor (as ENV's GRID).
    const double grid_beat = beat_at(start);
    const double origin = std::max(st.anchor_beat, meter_at(grid_beat));
    if (origin != st.stp_origin) {
        st.stp_beat -= origin - st.stp_origin;
        st.stp_origin = origin;
    }
    const auto feel = static_cast<LfoFeel>(std::min<std::size_t>(index_of(v[at(StepSetting::feel)]), 2));
    const std::uint32_t bpb = beats_per_bar_at(grid_beat);
    double length = step_length_beats(index_of(v[at(StepSetting::length)]), feel, bpb);
    bool landed = false; // a modulated length (issue #300)
    double since_line = 0.0;
    if (st.length_next != v[at(StepSetting::length)]) {
        const double next = step_length_beats(index_of(st.length_next), feel, bpb);
        landed = land_length(m, grid_beat, origin, std::min(length, next), since_line);
        if (landed) {
            length = next;
        }
    }
    const double beat = grid_beat - origin;
    const auto p = static_cast<std::int64_t>(std::floor(beat / length + 1e-9));
    const bool synced = st.stp_synced;
    const bool dirty = st.stp_dirty;
    const std::int64_t was = st.stp_period;
    const double prev = st.stp_beat;
    st.stp_beat = beat;
    st.stp_period = p;
    st.stp_synced = true;
    st.stp_dirty = false;
    const auto count = static_cast<std::int64_t>(
        step_count_of_stored(index_of(v[at(StepSetting::count)])));
    st.stp_index = static_cast<int>(((p % count) + count) % count);
    if (synced && p == was && !dirty && !landed) {
        return;
    }
    const double target = step_value(m, p);
    if (st.stp_jump) {
        st.stp_jump = false; // the first value lands at once
        st.note_from = st.note_to = target;
        st.note_glide = 0.0;
        st.note_t = 0.0;
        return;
    }
    if (target == st.note_to) {
        return; // already there or on its way: the glide goes on
    }
    // A step boundary crossed since the last sub-block's first frame starts
    // the glide at its frame, found between the two (as RANDOM's GRID, ADR
    // 0140); a changed setting, a resync or a jump of the grid glides from
    // this sub-block.
    const double boundary = static_cast<double>(p) * length;
    double t = 0.0;
    if (landed) {
        t = since_line; // the line is the step's start, or inside a longer step
    } else if (synced && p != was && beat > prev && boundary > prev - 1e-9 * length) {
        t = std::clamp(st.stp_span * (beat - boundary) / (beat - prev), 0.0, st.stp_span);
    }
    step_glide(m, t, target);
}

void ModMatrix::pressure(std::uint32_t track, float value, std::uint32_t frame) noexcept
{
    if (track >= pressure_.size() || value != value) {
        return;
    }
    pressure_[track] = std::clamp(value, 0.0f, 1.0f);
    if (!running_) {
        return;
    }
    for (std::size_t m = 0; m < modulator_count; ++m) {
        const State& st = state_[m];
        if (st.type == ModType::note && st.note_track == track &&
            static_cast<NoteSource>(index_of(values(m)[at(NoteSetting::source)])) ==
                NoteSource::aftertouch) {
            note_retarget(m, after_frame(frame));
        }
    }
}

void ModMatrix::bend(std::uint32_t track, float value, std::uint32_t frame) noexcept
{
    if (track >= bend_.size() || value != value) {
        return;
    }
    bend_[track] = std::clamp(value, -1.0f, 1.0f);
    if (!running_) {
        return;
    }
    for (std::size_t m = 0; m < modulator_count; ++m) {
        const State& st = state_[m];
        if (st.type == ModType::note && st.note_track == track &&
            static_cast<NoteSource>(index_of(values(m)[at(NoteSetting::source)])) ==
                NoteSource::pitch) {
            note_retarget(m, after_frame(frame));
        }
    }
}

void ModMatrix::scene_launch(std::uint32_t frame) noexcept
{
    if (!running_) {
        return;
    }
    for (std::size_t m = 0; m < modulator_count; ++m) {
        const State& st = state_[m];
        if (st.type == ModType::lfo && st.retrigger == LfoRetrigger::scene) {
            restart(m, frame);
        }
        if (st.type == ModType::step && st.stp_retrigger == StepRetrigger::scene) {
            State& s = state_[m];
            s.anchor_beat = beat_at(frame);
            s.stp_origin = s.anchor_beat; // stp_beat counts from the launch (ADR 0327: then the later meter anchor)
            if (s.stp_jump) {
                s.stp_synced = false; // its first sub-block lands on step 1
                continue;
            }
            // Step 1 from the launch's frame: the next sub-block measures
            // from here (beat 0 from the anchor, after_frame frames back).
            const double after = after_frame(frame);
            s.stp_period = 0;
            s.stp_beat = 0.0;
            s.stp_span = after;
            s.stp_synced = true;
            const double target = step_value(m, 0);
            if (target != s.note_to) {
                step_glide(m, after, target);
            }
        }
    }
}

double ModMatrix::scene_target(std::size_t m) const noexcept
{
    if (scene_ != 0 && scene_table_ != nullptr) {
        if (const ModSceneValue* v = scene_table_->find(m, scene_); v != nullptr) {
            return static_cast<double>(v->value);
        }
    }
    return static_cast<double>(values(m)[at(SceneModSetting::default_value)]);
}

void ModMatrix::scene_glide(std::size_t m, double after, double target) noexcept
{
    State& st = state_[m];
    st.note_from = note_level(m, st.note_t - after); // from where it is at the change
    st.note_to = target;
    st.note_glide = ms_to_frames(values(m)[at(SceneModSetting::smooth_ms)], sample_rate_);
    st.note_t = after;
}

void ModMatrix::scene_change(std::uint32_t scene, std::uint32_t frame) noexcept
{
    if (scene == scene_) {
        return;
    }
    scene_ = scene;
    if (!running_) {
        return;
    }
    for (std::size_t m = 0; m < modulator_count; ++m) {
        if (state_[m].type != ModType::scene) {
            continue;
        }
        const double target = scene_target(m);
        if (target != state_[m].note_to) {
            scene_glide(m, after_frame(frame), target); // SMOOTH 0: lands on the change's frame
        }
    }
}

void ModMatrix::run(std::size_t m, std::uint32_t start, std::uint32_t frames) noexcept
{
    State& st = state_[m];
    if (st.type == ModType::scene) {
        // A table or DEFAULT edit (or a sum on DEFAULT, ADR 0145) glides from
        // this sub-block; a scene change already set its glide (scene_change).
        if (const double target = scene_target(m); target != st.note_to) {
            scene_glide(m, 0.0, target);
        }
        st.out = static_cast<float>(std::clamp(note_level(m, st.note_t), 0.0, 1.0));
        st.note_t += static_cast<double>(frames);
        return;
    }
    if (st.type == ModType::env) {
        if (st.env_trigger == EnvTrigger::grid) {
            env_grid(m, start);
        }
        st.out = static_cast<float>(std::clamp(env_level(m, st.env_t), 0.0, 1.0));
        st.env_t += static_cast<double>(frames);
        st.env_span = static_cast<double>(frames);
        return;
    }
    if (st.type == ModType::note) {
        st.out = static_cast<float>(std::clamp(note_level(m, st.note_t), 0.0, 1.0));
        st.note_t += static_cast<double>(frames);
        return;
    }
    if (st.type == ModType::random) {
        if (st.rnd_trigger == RandomTrigger::grid) {
            random_grid(m, start);
        }
        st.out = static_cast<float>(std::clamp(note_level(m, st.note_t), 0.0, 1.0));
        st.note_t += static_cast<double>(frames);
        st.rnd_span = static_cast<double>(frames);
        return;
    }
    if (st.type == ModType::step) {
        step_grid(m, start);
        st.out = static_cast<float>(std::clamp(note_level(m, st.note_t), 0.0, 1.0));
        st.note_t += static_cast<double>(frames);
        st.stp_span = static_cast<double>(frames);
        return;
    }
    if (st.type == ModType::lfo) {
        const auto& v = values(m);
        double position = 0.0;
        if (static_cast<LfoRateMode>(index_of(v[at(LfoSetting::rate_mode)])) == LfoRateMode::synced) {
            // ADR 0327: FREE and SCENE count from the later of the anchor and
            // the meter anchor; NOTE from the note.
            const double beat = beat_at(start);
            const auto feel = static_cast<LfoFeel>(index_of(v[at(LfoSetting::feel)]));
            const std::uint32_t bpb = beats_per_bar_at(beat);
            double cycle = lfo_cycle_beats(index_of(v[at(LfoSetting::division)]), feel, bpb);
            const double origin =
                st.retrigger == LfoRetrigger::note ? st.anchor_beat : std::max(st.anchor_beat, meter_at(beat));
            if (st.length_next != v[at(LfoSetting::division)]) { // a modulated division (issue #300)
                const double next = lfo_cycle_beats(index_of(st.length_next), feel, bpb);
                double since_line = 0.0;
                if (land_length(m, beat, origin, std::min(cycle, next), since_line)) {
                    cycle = next;
                }
            }
            position = (beat - origin) / cycle;
        } else {
            position = st.position;
            st.position += static_cast<double>(frames) * static_cast<double>(v[at(LfoSetting::free_hz)]) / sample_rate_;
        }
        position += static_cast<double>(v[at(LfoSetting::phase_deg)]) / 360.0;
        st.out = lfo_value(static_cast<LfoShape>(index_of(v[at(LfoSetting::shape)])), position,
                           static_cast<std::uint32_t>(m));
        return;
    }
    if (st.type == ModType::macro) {
        if (macro_reads(m)) { // issue #441: the result, glided over SMOOTH
            bool bi = false;
            const float target = macro_result(m, bi);
            st.bi = bi;
            if (st.macro_jump) {
                st.macro_jump = false;
                st.out = st.target = target;
                st.left = 0;
                return;
            }
            macro_to(m, target);
        }
        if (st.left == 0) {
            return;
        }
        if (frames >= st.left) {
            st.left = 0;
            st.out = st.target;
            return;
        }
        st.left -= frames;
        st.out = st.target - st.step * static_cast<float>(st.left); // lands on the target exactly
    }
}

void ModMatrix::run_gate(std::size_t m, std::uint32_t frames) noexcept
{
    State& st = state_[m];
    Gate& g = st.gate;
    const Values& v = values(m);
    const GateZone zone = gate_zone(st.out, v[at(GateSetting::low)], v[at(GateSetting::high)]);
    const float target = gate_value(zone, st.out, v);
    if (g.fresh) {
        g.fresh = false;
        g.zone = zone;
        g.length = 0.0;
    } else if (zone != g.zone) {
        // From the last output, which was the last sub-block's first frame's
        // (so the glide has already run that sub-block's frames, as MACRO's).
        g.zone = zone;
        g.from = static_cast<double>(g.out);
        g.length = ms_to_frames(v[at(GateSetting::smooth_ms)], sample_rate_);
        g.t = static_cast<double>(last_span_);
    }
    if (g.t < g.length) {
        g.out = static_cast<float>(g.from + (static_cast<double>(target) - g.from) * (g.t / g.length));
        g.t += static_cast<double>(frames);
    } else {
        g.out = target; // landed exactly
    }
}

void ModMatrix::apply(const ModRequest& request) noexcept
{
    if (request.modulator >= modulator_count) {
        return;
    }
    const ModulatorSettings& now = bank_.modulator(request.modulator);
    const ModType type = now.type;
    const std::size_t length = modulator_length_setting(type);
    const float length_was = length < mod_setting_count ? now.values[length] : 0.0f;
    if (bank_.apply(request, index_) != ModResult::ok) {
        return;
    }
    switch (request.op) {
    case ModOp::set_modulator:
    case ModOp::set_setting: {
        // The player's own change of a synced length doesn't wait (issue #300).
        const bool length_now = now.type != type || (length < mod_setting_count && now.values[length] != length_was);
        (void)update_effective(request.modulator, length_now); // the new base under the sums it has (issue #117)
        configure(request.modulator);
        break;
    }
    case ModOp::clear:
        (void)update_effective(request.modulator, true);
        configure(request.modulator);
        dirty_ = true;
        break;
    case ModOp::assign:
    case ModOp::remove:
    case ModOp::truncate: dirty_ = true; break;
    case ModOp::master_range: break; // the engine reads it from the bank
    }
}

void ModMatrix::begin_block(std::uint32_t frames, std::size_t selected) noexcept
{
    frames_ = frames;
    sub_count_ = (frames + mod_sub_block - 1) / mod_sub_block;
    evaluated_ = 0;
    dirty_ = true; // SEL targets resolve to `selected` (resolve)
    if (selected != selected_) {
        selected_ = selected;
        if (running_) {
            follow_selection();
        }
    }
}

std::uint32_t ModMatrix::heard_track(float setting) const noexcept
{
    const std::size_t track = index_of(setting);
    return track == mod_note_track_selected ? static_cast<std::uint32_t>(selected_)
                                            : static_cast<std::uint32_t>(track);
}

void ModMatrix::follow_selection() noexcept
{
    // Issue #118 (ADR 0146): the sources with a SEL note track hear the new
    // track from this block's first frame (0 frames before the next
    // sub-block's). The old track's notes are let go: their note-offs go to
    // the old track, which is no longer heard.
    for (std::size_t m = 0; m < modulator_count; ++m) {
        State& st = state_[m];
        const auto& v = values(m);
        if (st.type == ModType::env) {
            if (index_of(v[at(EnvSetting::note_track)]) == mod_note_track_selected &&
                (st.env_held[0] != 0 || st.env_held[1] != 0)) {
                st.env_held = {};
                env_stop(m, 0.0); // ADSR releases; AD runs its course
            }
        } else if (st.type == ModType::note) {
            if (index_of(v[at(NoteSetting::note_track)]) == mod_note_track_selected &&
                st.note_track != selected_) {
                if (st.note_count > 0) { // as a note-off of every held note: HOLD keeps the latest's value
                    st.note_last_pitch = st.note_order[st.note_count - 1];
                    st.note_last_velocity = st.note_velocity[st.note_last_pitch];
                    st.note_has_last = true;
                    st.note_count = 0;
                }
                st.note_track = static_cast<std::uint32_t>(selected_);
                note_retarget(m, 0.0); // FALL glides to 0; AFTERTOUCH / PITCH to the new track's
            }
        } else if (st.type == ModType::random) {
            if (index_of(v[at(RandomSetting::note_track)]) == mod_note_track_selected) {
                st.rnd_track = static_cast<std::uint32_t>(selected_); // the count goes on
            }
        }
        // LFO: heard_track() reads the selection at each note; its phase goes on.
    }
}

float ModMatrix::sum_at(const ModAddress& target, std::uint32_t frame) noexcept
{
    const bool per_track = mod_domain_layout(target.domain).per_track;
    float sum = 0.0f;
    for (const ModAssignment& a : bank_.assignments()) {
        if (a.target.domain != target.domain || a.target.slot != target.slot || a.target.param != target.param) {
            continue;
        }
        const std::size_t track = a.follow_selected && per_track ? selected_ : a.target.track;
        if (track == target.track && state_[a.modulator].sounding) {
            sum += mod_contribution(a.from, a.to, output_at(a.modulator, frame));
        }
    }
    return sum;
}

float ModMatrix::output_at(std::size_t m, std::uint32_t frame) noexcept
{
    State& st = state_[m];
    const State state = st;
    const Values eff = eff_[m];
    const std::uint32_t span = last_span_;
    const std::uint32_t next = std::min(evaluated_ * mod_sub_block, frames_);
    std::uint32_t n = 0;
    if (frame >= next) { // the next sub-block's first frame: as evaluate() will run it
        n = std::min(mod_sub_block, frames_ - std::min(frame, frames_));
        if (set_pending_ && ((set_update_ >> m) & 1u) != 0 && update_effective(m, false)) {
            configure(m);
        }
    } else {
        // Inside the last one: the counters, at the next one's first frame,
        // go back to `frame`, and the spans end there.
        const std::uint32_t back = next - frame;
        const auto d = static_cast<double>(back);
        st.note_t -= d;
        st.env_t -= d;
        st.env_span -= d;
        st.rnd_span -= d;
        st.stp_span -= d;
        if (st.type == ModType::lfo) {
            st.position -= d * static_cast<double>(values(m)[at(LfoSetting::free_hz)]) / sample_rate_;
        }
        if (st.gate.t < st.gate.length) { // still gliding
            st.gate.t -= d;
        }
        last_span_ -= std::min(back, last_span_);
    }
    run(m, frame, n);
    if (st.gate_on) {
        run_gate(m, n);
    }
    const float out = st.output();
    st = state;
    eff_[m] = eff;
    last_span_ = span;
    return out;
}

void ModMatrix::resolve() noexcept
{
    dirty_ = false;
    const std::span<const ModAssignment> list = bank_.assignments();
    for (std::size_t i = 0; i < list.size(); ++i) {
        ModAddress address = list[i].target;
        if (list[i].follow_selected && mod_domain_layout(address.domain).per_track) {
            address.track = static_cast<std::uint8_t>(selected_);
        }
        const std::size_t dense = selected_ < 256 ? index_.index(address) : ModParamIndex::npos;
        if (dense == ModParamIndex::npos) {
            slot_of_assignment_[i] = -1;
            continue;
        }
        std::int16_t slot = slot_of_[dense];
        if (slot < 0) {
            if (slot_count_ == mod_assignment_capacity) {
                slot_of_assignment_[i] = -1; // many targets swapped within one block: from the next
                continue;
            }
            slot = static_cast<std::int16_t>(slot_count_++);
            slot_of_[dense] = slot;
            slot_index_[static_cast<std::size_t>(slot)] = static_cast<std::uint32_t>(dense);
            if (address.domain == ModDomain::modulator) {
                set_slot_[set_slot_count_++] = slot; // issue #117
            }
            // New in the middle of a block: nothing in the sub-blocks before.
            std::fill_n(sums_.data() + static_cast<std::size_t>(slot) * stride_, evaluated_, 0.0f);
        }
        slot_of_assignment_[i] = slot;
    }
}

void ModMatrix::evaluate(std::uint32_t k) noexcept
{
    const std::uint32_t start = k * mod_sub_block;
    const std::uint32_t n = std::min(mod_sub_block, frames_ - start);
    if (set_pending_) {
        apply_setting_sums(); // the sums of the sub-block before (issue #117)
    }
    high_ = 0;
    if (running_) {
        for (std::size_t m = 0; m < modulator_count; ++m) { // bank order, M1 first
            if (state_[m].type != ModType::none) {
                run(m, start, n);
                if (state_[m].gate_on) {
                    run_gate(m, n);
                }
                if (state_[m].sounding && state_[m].output() >= 0.5f) {
                    high_ |= std::uint32_t{1} << m; // issue #303
                }
            }
        }
        beats_[1] = beats_[0]; // issue #300
        beats_[0] = beat_at(start);
        beats_known_ = std::min(beats_known_ + 1u, 2u);
    } else {
        beats_known_ = 0;
    }
    span_before_ = last_span_;
    last_span_ = n;
    for (std::size_t m = 0; m < modulator_count; ++m) { // issue #302
        outputs_[m * stride_ + k] = state_[m].sounding ? std::max(state_[m].output(), 0.0f) : rate_source_none;
    }
    float* sums = sums_.data();
    for (std::size_t s = 0; s < slot_count_; ++s) {
        sums[s * stride_ + k] = 0.0f;
    }
    const std::span<const ModAssignment> list = bank_.assignments();
    for (std::size_t i = 0; i < list.size(); ++i) {
        const std::int16_t slot = slot_of_assignment_[i];
        const ModAssignment& a = list[i];
        const State& st = state_[a.modulator];
        if (slot < 0 || !st.sounding) {
            continue;
        }
        sums[static_cast<std::size_t>(slot) * stride_ + k] += mod_contribution(a.from, a.to, st.output());
    }
    if (set_slot_count_ > 0 || set_mask_ != 0) {
        collect_setting_sums(k);
    }
}

namespace {

// The modulator's synced length counts on the grid now: a modulated change
// waits for a line (issue #300). Not an LFO in FREE Hz or a RANDOM on NOTE.
[[nodiscard]] bool length_on_grid(const ModulatorSettings& s) noexcept
{
    switch (s.type) {
    case ModType::lfo:
        return static_cast<LfoRateMode>(index_of(s.values[at(LfoSetting::rate_mode)])) == LfoRateMode::synced;
    case ModType::random:
        return static_cast<RandomTrigger>(index_of(s.values[at(RandomSetting::trigger)])) == RandomTrigger::grid;
    default: return s.type == ModType::step;
    }
}

} // namespace

bool ModMatrix::land_length(std::size_t m, double beat, double origin, double line, double& after) noexcept
{
    State& st = state_[m];
    // The lines since the last sub-block; for a value that just moved, since
    // the one before it, as its sum is the last sub-block's (ADR 0145).
    const std::uint32_t back = st.length_moved ? 2 : 1;
    st.length_moved = false;
    after = 0.0;
    // Nothing to count from yet, or a grid that stands still: at once.
    if (beats_known_ >= back && beat != beats_[0]) {
        const double n = std::floor((beat - origin) / line + 1e-9);
        if (n == std::floor((beats_[back - 1] - origin) / line + 1e-9)) {
            return false;
        }
        // The line's frame, found between two sub-blocks' first frames (as
        // ENV's GRID, ADR 0138); after a jump of the grid, this sub-block's.
        const double b = origin + n * line;
        if (b > beats_[0] && beat > beats_[0]) {
            after = static_cast<double>(last_span_) * std::max(beat - b, 0.0) / (beat - beats_[0]);
        } else if (back == 2 && beat > beats_[0] && b > beats_[1]) {
            after = static_cast<double>(last_span_) +
                    static_cast<double>(span_before_) * (beats_[0] - b) / (beats_[0] - beats_[1]);
        }
    }
    eff_[m][modulator_length_setting(st.type)] = st.length_next;
    return true;
}

bool ModMatrix::update_effective(std::size_t m, bool length_now) noexcept
{
    const ModulatorSettings& s = bank_.modulator(m);
    State& st = state_[m];
    const std::size_t length = modulator_length_setting(s.type);
    const bool length_waits = !length_now && length_on_grid(s);
    Values& e = eff_[m];
    const Values& sum = set_sum_[m];
    bool moved = false;
    for (std::size_t i = 0; i < mod_setting_count; ++i) {
        const float v = modulator_setting_effective(s.type, i, s.values[i], sum[i]);
        if (i == length) {
            st.length_moved = length_waits && (st.length_moved || v != st.length_next);
            st.length_next = v;
            if (length_waits) {
                continue; // run() lands it on its line (issue #300)
            }
        }
        if (v != e[i]) {
            e[i] = v;
            moved = true;
        }
    }
    return moved;
}

void ModMatrix::apply_setting_sums() noexcept
{
    set_pending_ = false;
    for (std::uint32_t mask = set_update_; mask != 0; mask &= mask - 1) {
        const auto m = static_cast<std::size_t>(std::countr_zero(mask));
        if (update_effective(m, false)) {
            configure(m); // as a set setting: a NOTE glides, a STEP checks its value, a MACRO glides
        }
    }
}

void ModMatrix::collect_setting_sums(std::uint32_t k) noexcept
{
    // Every sum of sub-block k on a modulator's setting is heard from
    // sub-block k + 1, whatever the bank order. A modulator whose sums went
    // to 0 is worked out once more, back to its own settings.
    for (std::uint32_t mask = set_mask_; mask != 0; mask &= mask - 1) {
        set_sum_[static_cast<std::size_t>(std::countr_zero(mask))].fill(0.0f);
    }
    const std::size_t base = index_.modulator(0, 0);
    std::uint32_t now = 0;
    for (std::size_t j = 0; j < set_slot_count_; ++j) {
        const auto slot = static_cast<std::size_t>(set_slot_[j]);
        const float v = sums_[slot * stride_ + k];
        const std::size_t at = slot_index_[slot] - base;
        const std::size_t m = at / mod_setting_count;
        set_sum_[m][at % mod_setting_count] = v;
        now |= v != 0.0f ? std::uint32_t{1} << m : 0u;
    }
    set_update_ = set_mask_ | now;
    set_mask_ = now;
    set_pending_ = set_update_ != 0;
}

void ModMatrix::advance(std::uint32_t to) noexcept
{
    if (!running_ && slot_count_ == 0 && bank_.assignment_count() == 0) {
        // Nothing to do: no cost without modulation. The sub-blocks passed
        // count as evaluated, so an assignment made later in the block
        // starts from the next one.
        const std::uint32_t passed = std::min(sub_count_, std::max(evaluated_, (to + mod_sub_block - 1) / mod_sub_block));
        for (std::size_t m = 0; m < modulator_count; ++m) { // issue #302: every modulator is empty
            std::fill_n(outputs_.data() + m * stride_ + evaluated_, passed - evaluated_, rate_source_none);
        }
        evaluated_ = passed;
        beats_known_ = 0;
        high_ = 0;
        if (set_mask_ != 0 || set_pending_) { // no modulator typed: nothing left on a setting (issue #117)
            for (Values& s : set_sum_) {
                s.fill(0.0f);
            }
            set_mask_ = set_update_ = 0;
            set_pending_ = false;
        }
        return;
    }
    if (dirty_) {
        resolve();
    }
    while (evaluated_ < sub_count_ && evaluated_ * mod_sub_block < to) {
        evaluate(evaluated_++);
    }
}

void ModMatrix::end_block() noexcept
{
    for (std::size_t s = 0; s < slot_count_; ++s) {
        slot_of_[slot_index_[s]] = -1;
    }
    slot_count_ = 0;
    set_slot_count_ = 0;
    dirty_ = true;
}

} // namespace pun::engine
