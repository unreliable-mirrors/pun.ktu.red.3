// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The modulation matrix (issue #108, ADR 0064, 0135, 0136): one global bank
// of 16 modulators and up to 256 assignments, all allocated up front.
//
// - ModBank: the modulators' settings and the assignment table, and the
//   rules for changing them (assign or change, remove, clear, refused when
//   full). The Engine keeps one on the control thread (what the UI reads,
//   and where a request is refused at once) and the matrix keeps one on the
//   audio thread; both apply the same ModRequests in the same order.
// - ModMatrix: the audio thread's side. Once per 32-frame sub-block of an
//   engine block (sub-block k: frames [32k, min(32k + 32, frames))), the
//   modulators run in bank order (M1 first), then every assignment adds
//   FROM + v x (TO - FROM) into its target's sum for that sub-block
//   (mod_contribution, ADR 0188). A target is
//   found by its dense index (ModParamIndex); offsets() gives the block's
//   per-sub-block sums of one target, or nullptr when nothing modulates it.
//   The processor adds the sum to its base in 0..1, clamps and maps back:
//   effective = clamp(base + sum, 0, 1).
// - Sources: every modulator puts out v in 0..1; an assignment maps it onto
//   its range FROM..TO (ADR 0188; TO below FROM inverts). A modulator
//   switched off (`on` false) adds nothing. Its GATE (issue #298, ADR 0343;
//   GateSetting) is the last stage of v: the assignments, the modulators it
//   drives and the readouts all get the gated value.
//
// The types (ADR 0064): LFO, ENV, NOTE, RANDOM, STEP and MACRO. MACRO (#108)
// LFO (#109, ADR 0137), ENV (#110, ADR 0138), NOTE (#111, ADR 0139),
// RANDOM (#112, ADR 0140) and STEP (#113, ADR 0141) run; SCENE (#258, ADR
// 0303) is the seventh, one value per scene. A type's settings are its slots in
// ModulatorSettings::values, named by its own enum (MacroSetting, ...).
//
// Modulator settings as targets (issue #117, ADR 0145): another modulator's
// continuous settings (modulator_setting_mod_spec) are targets in the
// modulator domain. Every sum of sub-block k on a setting is heard from
// sub-block k + 1, whatever the bank order (no loop can feed back within a
// sub-block); the modulator then runs on the effective setting as if it had
// been set (an LFO keeps its phase, ENV times latch at the trigger, a MACRO
// glides over its smoothing).
//
// Synced lengths as targets (issue #300, ADR 0345, 0346): the LFO's division,
// STEP's length and RANDOM's division (modulator_length_setting). The sum
// moves them along their list (a higher index is longer, as the controls
// turn), rounded to the nearest entry. A modulated change waits for the next
// grid line of the shorter of the length playing and the new one (FEEL
// included), counted from what the modulator counts from (the meter anchor,
// the last note or scene launch); the latest value wins. From there the
// modulator is where one set to that length would be. A line crossed in the
// sub-block that made the sum still counts: a modulator that steps on the
// line changes the length on that line. Without a grid to wait for (an LFO in
// FREE Hz, a RANDOM on NOTE) the change is immediate, and so is the player's
// own change of the length, as without modulation.
//
// Time and events (ADR 0137): the render loop tells the matrix where the
// bar grid is (set_time: at the block's start and at the start of each
// stretch, before that stretch's notes), feeds it every track's notes after
// their MIDI FX at their frames (note) and every scene launch at its frame
// (scene_launch). A modulator's value in a sub-block is its value at the
// sub-block's first frame.
//
// No allocation, locks, I/O or waiting on the audio thread (ADR 0003):
// ModMatrix allocates in init() / prepare() (control thread).

#include <pun/engine/clock.hpp>
#include <pun/engine/mod_params.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace pun::engine {

inline constexpr std::size_t modulator_count = 16;
inline constexpr std::size_t mod_assignment_capacity = 256;
inline constexpr std::uint32_t mod_sub_block = 32; // frames
// A type's own settings, 0..20: STEP has the most, its 4 settings, its 16
// step values and its FEEL (ADR 0141, 0324; 16 until #113, 20 until #285).
inline constexpr std::size_t mod_type_setting_count = 21;
// Then the modulator's GATE (GateSetting, issue #298), 21..26 for every type.
inline constexpr std::size_t mod_setting_count = mod_type_setting_count + 6;
// SEL for a note-driven source's note_track (issue #118, ADR 0146): 255
// hears the selected track (as the block starts) instead of a fixed one.
// On a selection change an ENV holding notes releases, a NOTE lets go of
// its held notes (HOLD keeps the latest's value, FALL glides to 0;
// AFTERTOUCH and PITCH glide to the new track's pressure and bend), a
// RANDOM keeps its count and an LFO its phase; the new track's notes are
// heard from the block's start.
inline constexpr std::uint32_t mod_note_track_selected = 255;

enum class ModType : std::uint8_t { none, lfo, env, note, random, step, macro, scene };

// An assignment's range (issue #162, ADR 0188): FROM and TO, offsets of
// -1..+1 of the target's control range from its value. The assignment adds
// FROM + v x (TO - FROM) with the modulator's output v (0..1); TO below FROM
// inverts it.
struct ModRange {
    float from = 0.0f;
    float to = 0.0f;

    friend bool operator==(const ModRange&, const ModRange&) = default;
};

// The form before ADR 0188 (sets and settings written before it): a depth d
// (-1..1) and a polarity. BI d is FROM -d, TO +d; UNI d is FROM 0, TO d (a
// negative d gives a TO below 0).
enum class ModPolarity : std::uint8_t { bi, uni };
[[nodiscard]] constexpr ModRange mod_range_of(float depth, ModPolarity polarity) noexcept
{
    return polarity == ModPolarity::bi ? ModRange{-depth, depth} : ModRange{0.0f, depth};
}

// The range a tap assigns (ADR 0188): LFO, RANDOM and STEP -25%..+25%; ENV,
// NOTE, MACRO and SCENE 0..+25%.
[[nodiscard]] constexpr ModRange default_mod_range(ModType type) noexcept
{
    return type == ModType::lfo || type == ModType::random || type == ModType::step ? ModRange{-0.25f, 0.25f}
                                                                                    : ModRange{0.0f, 0.25f};
}

// What an assignment with range from..to adds at the modulator's output v
// (0..1): FROM + v x (TO - FROM), one multiply-add. A symmetric range (FROM =
// -TO) is worked out as TO x (2v - 1), the same value, so that a BI
// assignment of a set written before ADR 0188 sums bit-identically.
[[nodiscard]] constexpr float mod_contribution(float from, float to, float v) noexcept
{
    return from == -to ? to * (2.0f * v - 1.0f) : from + v * (to - from);
}

// MACRO's settings: its value (0..1) and how long it glides to a new one
// (linear, 0..10000 ms; 0 jumps). Issue #441 (ADR 0464): two inputs and an
// operation, all whole numbers:
// - a: what input A reads, 0 KNOB (the MACRO's own value) or 1..16 for
//   M1..M16 (macro_a_of).
// - a_inv, b_inv: 0 / 1, INV on the input: it mirrors in its own range (a BI
//   input -x, a UNI one 1 - x; KNOB is UNI).
// - op: MacroOp, the operation on A and B (default AxB).
// - b: input B, 0 NONE (the output is A), 1 KNOB or 2..17 for M1..M16
//   (macro_b_of).
// The defaults (A KNOB, B NONE, no INV) are the MACRO before #441 exactly. An
// input is read as it is in this sub-block when it is earlier in the bank,
// else as it was in the one before; a MACRO reading itself reads KNOB (A) or
// NONE (B); an input switched off or empty is 0 in its range. BI inputs are
// LFO, RANDOM, STEP and a MACRO with a BI result (mod_output_bipolar); a BI
// input x is 2v - 1 of its output v. The result is BI when either input is,
// else UNI, clamped to its range (macro_combine), and put out as v = (x + 1)
// / 2 (BI) or x (UNI); SMOOTH glides the result as it glides the value.
enum class MacroSetting : std::uint8_t { value, smoothing_ms, a, a_inv, op, b, b_inv };
inline constexpr float macro_smoothing_max_ms = 10000.0f;
inline constexpr float macro_default_smoothing_ms = 20.0f;
enum class MacroOp : std::uint8_t { add, sub, mul, div, min, max };
inline constexpr std::size_t macro_op_count = 6;
inline constexpr MacroOp macro_default_op = MacroOp::mul;
inline constexpr float macro_a_choices = 1.0f + 16.0f; // KNOB, M1..M16
inline constexpr float macro_b_choices = 2.0f + 16.0f; // NONE, KNOB, M1..M16
inline constexpr float macro_b_knob = 1.0f;
// A/B with |B| below this gives the clamp with A's sign (ADR 0464).
inline constexpr float macro_div_min = 1.0f / 64.0f;
[[nodiscard]] constexpr float macro_a_of(std::size_t modulator) noexcept
{
    return static_cast<float>(modulator) + 1.0f;
}
[[nodiscard]] constexpr float macro_b_of(std::size_t modulator) noexcept
{
    return static_cast<float>(modulator) + 2.0f;
}
// What an input reads: NONE, KNOB, or modulator `modulator` (0..15).
struct MacroInput {
    enum class Kind : std::uint8_t { none, knob, modulator };
    Kind kind = Kind::none;
    std::size_t modulator = 0;

    friend bool operator==(const MacroInput&, const MacroInput&) = default;
};
// Inputs A and B of MACRO `self`'s settings (itself: KNOB, NONE).
[[nodiscard]] MacroInput macro_input_a(const std::array<float, mod_setting_count>& values, std::size_t self) noexcept;
[[nodiscard]] MacroInput macro_input_b(const std::array<float, mod_setting_count>& values, std::size_t self) noexcept;
// The operation on two outputs va, vb (0..1) of BI (a_bi, b_bi) or UNI
// inputs: INV, then op, clamped; the output v (0..1). `has_b` false: A after
// INV. `bi` gets the result's polarity.
[[nodiscard]] float macro_combine(float va, bool a_bi, bool a_inv, bool has_b, float vb, bool b_bi, bool b_inv,
                                  MacroOp op, bool& bi) noexcept;

// LFO's settings (issue #109, ADR 0064, 0137). Choices are stored as whole
// numbers (clamp_modulator_setting rounds them).
// - shape: LfoShape (SINE, TRIANGLE, SAW, SQUARE, S&H).
// - rate_mode: LfoRateMode, synced to the bar grid or FREE in Hz.
// - division: synced cycle, 0..8: 1/32, 1/16, 1/8, 1/4, 1/2, 1 bar, 2, 4,
//   8 bars (a beat is a quarter note; a bar is the grid's beats per bar).
// - feel: LfoFeel, the synced cycle straight, triplet (x 2/3) or dotted
//   (x 3/2), as TREMOLO's and ARP's feel (0079, 0096).
// - free_hz: FREE's rate, 0.01..40 Hz.
// - phase_deg: the phase offset, 0..360 degrees (added before the shape).
// - retrigger: LfoRetrigger FREE / NOTE / SCENE.
// - note_track: the track whose note-ons (after its MIDI FX) restart a NOTE
//   LFO, 0..255 (a track the engine doesn't have never restarts it;
//   mod_note_track_selected: SEL).
enum class LfoSetting : std::uint8_t { shape, rate_mode, division, feel, free_hz, phase_deg, retrigger, note_track };
enum class LfoShape : std::uint8_t { sine, triangle, saw, square, sample_hold };
enum class LfoRateMode : std::uint8_t { synced, free };
enum class LfoFeel : std::uint8_t { straight, triplet, dotted };
enum class LfoRetrigger : std::uint8_t { free, note, scene };
inline constexpr std::size_t lfo_shape_count = 5;
inline constexpr std::size_t lfo_division_count = 9;
inline constexpr std::size_t lfo_default_division = 5; // 1 bar
inline constexpr float lfo_min_hz = 0.01f;
inline constexpr float lfo_max_hz = 40.0f;
inline constexpr float lfo_default_hz = 1.0f;
// A division's cycle in beats (bars as `beats_per_bar` beats), feel applied.
[[nodiscard]] double lfo_cycle_beats(std::size_t division, LfoFeel feel, std::uint32_t beats_per_bar) noexcept;
// The shape's value (0..1) at `position` cycles (any real number: its whole
// part is the cycle, which S&H draws its value from with `seed`). SINE and
// TRIANGLE start at the middle rising, SAW at its bottom rising, SQUARE high
// for the first half; S&H holds a value per cycle.
[[nodiscard]] float lfo_value(LfoShape shape, double position, std::uint32_t seed) noexcept;

// ENV's settings (issue #110, ADR 0064, 0138). Choices are whole numbers.
// - mode: EnvMode ADSR (holds the sustain while a note is held, releases on
//   the last note-off) or AD (attack, then decay to 0; note-offs ignored).
// - attack_ms, decay_ms, release_ms: 0..30000 ms (the amp envelope's 30 s).
// - sustain: 0..1 of the peak (ADSR only), read live.
// - trigger: EnvTrigger NOTE (note-ons on note_track after its MIDI FX) or
//   GRID (every grid_division on the bar grid; the gate is half the period).
// - grid_division: EnvGrid 1/4, 1/2 or 1 bar.
// - velocity: 0..1, how far the note's velocity scales the peak:
//   peak = 1 - velocity + velocity x note velocity (GRID: velocity 1).
// - note_track: 0..255 (a track the engine doesn't have never fires;
//   mod_note_track_selected: SEL).
// The curves are the amp envelope's (ADR 0055): a linear attack, decay and
// release on AmpEnvelope::curve. A note-on retriggers from the level it has
// reached (the attack rises from there to the peak at the attack's slope).
// Attack, decay and release times latch at the trigger (release at the
// note-off); a change is heard from the next one.
enum class EnvSetting : std::uint8_t {
    mode,
    attack_ms,
    decay_ms,
    sustain,
    release_ms,
    trigger,
    grid_division,
    velocity,
    note_track,
};
enum class EnvMode : std::uint8_t { adsr, ad };
enum class EnvTrigger : std::uint8_t { note, grid };
enum class EnvGrid : std::uint8_t { quarter, half, bar };
inline constexpr float env_max_ms = 30000.0f;
inline constexpr float env_default_attack_ms = 10.0f;
inline constexpr float env_default_decay_ms = 300.0f;
inline constexpr float env_default_sustain = 0.5f;
inline constexpr float env_default_release_ms = 300.0f;
// A GRID ENV's period in beats: 1, 2, or a bar of `beats_per_bar`.
[[nodiscard]] double env_grid_beats(EnvGrid division, std::uint32_t beats_per_bar) noexcept;

// NOTE's settings (issue #111, ADR 0064, 0139). Choices are whole numbers.
// - source: NoteSource VELOCITY (the note's velocity x 127), PITCH (the
//   note number plus the track's pitch bend, +-2 semitones), NOTE NUMBER
//   (the note number alone) or AFTERTOUCH (the track's channel pressure x
//   127).
// - low, high: the window, 0..127 in the source's units: low maps to 0 and
//   high to 1, linearly, clamped outside. low > high inverts; low == high
//   is a step (1 from low up).
// - glide_ms: 0..5000 ms, a linear glide to each new value that takes this
//   long whatever the distance (0 jumps).
// - release: NoteRelease HOLD (keep the value after the last note-off) or
//   FALL (glide to 0). The note sources only: AFTERTOUCH follows the
//   pressure whether a note is held or not.
// - note_track: 0..255 (a track the engine doesn't have never moves it;
//   mod_note_track_selected: SEL).
// With several notes held the latest wins; letting it go returns to the
// latest still held. 0 before the first note.
enum class NoteSetting : std::uint8_t { source, low, high, glide_ms, release, note_track };
enum class NoteSource : std::uint8_t { velocity, pitch, note_number, aftertouch };
enum class NoteRelease : std::uint8_t { hold, fall };
inline constexpr float note_window_max = 127.0f;
inline constexpr float note_glide_max_ms = 5000.0f;
inline constexpr double note_bend_semitones = 2.0;
// The window: `x` (0..127 units) to 0..1.
[[nodiscard]] float note_window(float x, float low, float high) noexcept;

// RANDOM's settings (issue #112, ADR 0064, 0140). Choices are whole numbers.
// - trigger: RandomTrigger NOTE (a new value at each note-on on note_track,
//   after its MIDI FX) or GRID (a new value at each division of the bar
//   grid).
// - division: GRID's period, 0..4: 1/16, 1/8, 1/4, 1/2, 1 bar.
// - seed: 0..9999 (whole numbers).
// - smoothing_ms: 0..5000 ms, a linear glide to each new value that takes
//   this long whatever the distance (0 jumps), latched at the trigger.
// - note_track: 0..255 (a track the engine doesn't have never triggers;
//   mod_note_track_selected: SEL).
// The k-th value is random_value(seed, modulator, k), uniform in 0..1: GRID's
// k is the grid's period number counted from the meter anchor (floor((beat -
// meter_beat) / period); ADR 0327: where the current meter started, the
// grid's origin if it never changed), so a render repeats at any block size and from any start; NOTE's
// k counts the note-ons since the type, the seed, the trigger or the track
// was set (or since prepare), and it puts out 0.5 before the first one.
enum class RandomSetting : std::uint8_t { trigger, division, seed, smoothing_ms, note_track };
enum class RandomTrigger : std::uint8_t { note, grid };
inline constexpr std::size_t random_division_count = 5;
inline constexpr std::size_t random_default_division = 2; // 1/4
inline constexpr float random_seed_max = 9999.0f;
inline constexpr float random_smoothing_max_ms = 5000.0f;
// A GRID RANDOM's period in beats: 1/4, 1/2, 1, 2, or a bar of `beats_per_bar`.
[[nodiscard]] double random_grid_beats(std::size_t division, std::uint32_t beats_per_bar) noexcept;
// The k-th value (0..1) of a RANDOM modulator with `seed`.
[[nodiscard]] float random_value(std::uint32_t seed, std::size_t modulator, std::int64_t k) noexcept;

// STEP's settings (issue #113, ADR 0064, 0141). Choices are whole numbers.
// - count: StepCount 3, 4, 6, 8, 12 or 16 steps (stored as 3, 0, 4, 1, 5, 2).
// - length: each step's length on the bar grid, 0..4: 1/16, 1/8, 1/4, 1/2,
//   1 bar (RANDOM's divisions).
// - glide_ms: 0..5000 ms, a linear glide to each step's value that takes
//   this long whatever the distance (0: hard steps), latched at the step.
// - retrigger: StepRetrigger FREE (locked to the grid's origin) or SCENE
//   (step 1 again at each scene launch).
// - value_0 ..: the 16 step values, 0..1 each (step_value_setting(i));
//   the steps past count are kept but not played.
// - feel: LfoFeel, each step's length straight, triplet (x 2/3) or dotted
//   (x 3/2), as the LFO's FEEL (issue #285, ADR 0324). After the step
//   values, so they keep their setting numbers; old sets load as straight.
// The playing step is floor((beat - anchor) / length) mod count, the length
// with its feel and the anchor being the meter anchor (FREE; ADR 0327: the
// grid's origin if the meter never changed) or the later of the last scene
// launch and the meter anchor (SCENE): FREE repeats from any start, at any block
// size.
enum class StepSetting : std::uint8_t { count, length, glide_ms, retrigger, value_0, feel = value_0 + 16 };
// The stored values of 4, 8 and 16 stay 0, 1, 2 (old sets keep their count);
// 3, 6 and 12 are new values after them (issue #284, ADR 0324). The order
// the editor, MIDI mapping and the panel knobs step through is ascending:
// step_counts_ascending.
enum class StepCount : std::uint8_t { four, eight, sixteen, three, six, twelve };
enum class StepRetrigger : std::uint8_t { free, scene };
inline constexpr std::size_t step_max_count = 16;
inline constexpr std::size_t step_count_choices = 6; // StepCount's values
inline constexpr std::size_t step_length_count = 5;
inline constexpr std::size_t step_default_count = 2;  // 16 steps
inline constexpr std::size_t step_default_length = 0; // 1/16
inline constexpr float step_glide_max_ms = 5000.0f;
// The counts in the order they are offered: 3, 4, 6, 8, 12, 16.
inline constexpr std::array<StepCount, step_count_choices> step_counts_ascending{
    StepCount::three, StepCount::four, StepCount::six, StepCount::eight, StepCount::twelve, StepCount::sixteen};
// The setting that holds step `i` (0..15).
[[nodiscard]] constexpr std::size_t step_value_setting(std::size_t i) noexcept
{
    return static_cast<std::size_t>(StepSetting::value_0) + i;
}
// 3, 4, 6, 8, 12 or 16.
[[nodiscard]] constexpr std::size_t step_count_of(StepCount count) noexcept
{
    switch (count) {
    case StepCount::three: return 3u;
    case StepCount::four: return 4u;
    case StepCount::six: return 6u;
    case StepCount::eight: return 8u;
    case StepCount::twelve: return 12u;
    case StepCount::sixteen: break;
    }
    return 16u;
}
// The count a stored value (a whole number, StepCount) stands for; a value
// past the last is the last's (12).
[[nodiscard]] constexpr std::size_t step_count_of_stored(std::size_t stored) noexcept
{
    return step_count_of(static_cast<StepCount>(stored < step_count_choices ? stored : step_count_choices - 1));
}
// A count's place in step_counts_ascending (0..5).
[[nodiscard]] constexpr std::size_t step_count_rank(StepCount count) noexcept
{
    for (std::size_t i = 0; i < step_counts_ascending.size(); ++i) {
        if (step_counts_ascending[i] == count) {
            return i;
        }
    }
    return step_counts_ascending.size() - 1;
}
static_assert(step_count_of(step_counts_ascending[0]) == 3 && step_count_of(step_counts_ascending[5]) == 16);
// A step's length in beats: 1/4, 1/2, 1, 2, or a bar of `beats_per_bar`;
// with a feel, x 2/3 (triplet) or x 3/2 (dotted), as lfo_cycle_beats.
[[nodiscard]] double step_length_beats(std::size_t length, LfoFeel feel, std::uint32_t beats_per_bar) noexcept;
[[nodiscard]] inline double step_length_beats(std::size_t length, std::uint32_t beats_per_bar) noexcept
{
    return step_length_beats(length, LfoFeel::straight, beats_per_bar);
}
static_assert(step_value_setting(step_max_count) == static_cast<std::size_t>(StepSetting::feel) &&
              static_cast<std::size_t>(StepSetting::feel) < mod_type_setting_count);

// SCENE's settings (issue #258, ADR 0303).
// - default_value: 0..1, the output with no current scene, or when the
//   current scene has no value of its own (unset).
// - smooth_ms: 0..5000 ms, a linear glide to each new value that takes this
//   long whatever the distance (0 jumps on the launch's frame), latched at
//   the change.
// Both are continuous, so both are targets (ADR 0145).
// Each scene's own value (0..1, or unset) lives in a table per modulator,
// keyed by scene id (ModSceneTable): scenes have no limit, the settings
// have 21 of their own. The current scene is the last launched one, from the
// frame its launch takes effect on (a SCENE button, learn, the song chain);
// single clips launched or stopped don't change it; there is none at the
// start, after STOP ALL, after the transport stops, and once every clip
// has stopped (ModMatrix::scene_change). The output is the current scene's
// value, else DEFAULT; on a change it glides there over SMOOTH, and a
// table or DEFAULT edit is heard from the next sub-block the same way.
enum class SceneModSetting : std::uint8_t { default_value, smooth_ms };
inline constexpr float scene_smooth_max_ms = 5000.0f;

// One scene's value in a SCENE modulator's table.
struct ModSceneValue {
    std::uint32_t scene = 0; // a SceneId (scene.hpp; 0 is no scene)
    float value = 0.0f;      // 0..1

    friend bool operator==(const ModSceneValue&, const ModSceneValue&) = default;
};

// Every SCENE modulator's per-scene values (the set ones only), each list by
// scene id ascending. Immutable once published to the audio thread (the
// Engine's SnapshotExchange): the audio thread only looks values up.
struct ModSceneTable {
    std::array<std::vector<ModSceneValue>, modulator_count> values{};

    // The value of `scene` in modulator `m`'s list, or nullptr when unset.
    [[nodiscard]] const ModSceneValue* find(std::size_t m, std::uint32_t scene) const noexcept;
};

// A note of a track after its MIDI FX (issue #109; ENV, NOTE and RANDOM
// hear the same feed, #110-#112).
struct ModNote {
    std::uint32_t track = 0;
    std::uint8_t pitch = 0;
    float velocity = 0.0f;
    bool on = false;
};

// The GATE (issue #298, ADR 0343): the last stage of a modulator's output v,
// the same settings for every type (modulator_settings_as keeps them through
// a type change).
// - on: 0 / 1 (default 0: v passes untouched). A switch, not a target.
// - low, low_to: v below LOW gives LOW TO; high, high_to: v above HIGH gives
//   HIGH TO. Between them v passes. All 0..1.
// - LOW = HIGH has no middle: v at or above it gives HIGH TO. LOW above HIGH
//   (by modulation) reads as HIGH = LOW.
// - smooth_ms: 0..2000 ms. A zone change (and turning the gate on) goes from
//   the last output to the new zone's value linearly over this long,
//   following that value if it moves; latched at the change. Turning the
//   gate off is immediate.
enum class GateSetting : std::uint8_t {
    on = static_cast<std::uint8_t>(mod_type_setting_count),
    low,
    low_to,
    high,
    high_to,
    smooth_ms
};
inline constexpr float gate_smooth_max_ms = 2000.0f;
static_assert(static_cast<std::size_t>(GateSetting::smooth_ms) == mod_setting_count - 1);

// Where the gate has v: below LOW, between (v passes), above HIGH.
enum class GateZone : std::uint8_t { low, pass, high };
[[nodiscard]] GateZone gate_zone(float v, float low, float high) noexcept;

// Every type's settings at 0 and the gate at its defaults: OFF, and an
// on/off switch at 50% once turned on (LOW 0.5 TO 0, HIGH 0.5 TO 1).
[[nodiscard]] constexpr std::array<float, mod_setting_count> empty_modulator_values() noexcept
{
    std::array<float, mod_setting_count> v{};
    v[static_cast<std::size_t>(GateSetting::low)] = 0.5f;
    v[static_cast<std::size_t>(GateSetting::high)] = 0.5f;
    v[static_cast<std::size_t>(GateSetting::high_to)] = 1.0f;
    return v;
}

struct ModulatorSettings {
    ModType type = ModType::none;
    bool on = true;
    std::array<float, mod_setting_count> values = empty_modulator_values();

    friend bool operator==(const ModulatorSettings&, const ModulatorSettings&) = default;
};

static_assert(modulator_mod_slots == modulator_count && modulator_mod_params == mod_setting_count);

// Modulator settings as targets (issue #117, ADR 0145): the range and curve
// of setting `setting` of a modulator of type `type`, in its own units, or
// nullptr for a choice, the seed, a track or an unused index. Continuous:
// MACRO value (linear) and smoothing (log); LFO FREE rate (log) and phase
// (linear); ENV attack, decay, release (log), sustain and velocity
// (linear); NOTE low and high (linear) and glide (log); RANDOM smoothing
// (log); STEP glide (log) and the 16 step values (linear); every type's GATE:
// LOW, LOW TO, HIGH, HIGH TO (linear) and SMOOTH (log). The times are
// log from 1 ms: a time of 0 maps to 0, and a sum that lands on 0 gives 0.
// And the synced lengths (issue #300; modulator_length_setting): linear over
// their indexes, 0 to the last; the effective value is the nearest index.
[[nodiscard]] const ModParamSpec* modulator_setting_mod_spec(ModType type, std::size_t setting) noexcept;
// The setting that holds a type's synced length: LfoSetting::division,
// StepSetting::length, RandomSetting::division; mod_setting_count for a type
// without one (issue #300).
[[nodiscard]] constexpr std::size_t modulator_length_setting(ModType type) noexcept
{
    switch (type) {
    case ModType::lfo: return static_cast<std::size_t>(LfoSetting::division);
    case ModType::step: return static_cast<std::size_t>(StepSetting::length);
    case ModType::random: return static_cast<std::size_t>(RandomSetting::division);
    case ModType::none:
    case ModType::env:
    case ModType::note:
    case ModType::macro:
    case ModType::scene: break;
    }
    return mod_setting_count;
}
// A setting's effective value under a sum (0..1 space): `base` as it is when
// the sum is 0 or the setting is not a target, else mapped through its spec
// (a log time landing on 0 gives 0) and clamped to the setting's range.
[[nodiscard]] float modulator_setting_effective(ModType type, std::size_t setting, float base, float sum) noexcept;

// A type's defaults (MACRO: value 0, 20 ms, A KNOB, AxB, B NONE).
[[nodiscard]] ModulatorSettings default_modulator_settings(ModType type) noexcept;
// Whether modulator `m` of `bank` puts out a BI signal (ADR 0464): LFO,
// RANDOM and STEP; a MACRO when an input is (through other MACROs, 16 deep
// at most); the others UNI.
[[nodiscard]] bool mod_output_bipolar(std::span<const ModulatorSettings, modulator_count> bank, std::size_t m) noexcept;
// The range a tap assigns for modulator `m` of `bank`: default_mod_range of
// its type, a BI MACRO's -25%..+25%.
[[nodiscard]] ModRange default_mod_range(std::span<const ModulatorSettings, modulator_count> bank,
                                         std::size_t m) noexcept;
// `now` as another type (the player picks a type): the type's defaults, with
// ON and the GATE kept; an empty slot's comes on.
[[nodiscard]] ModulatorSettings modulator_settings_as(const ModulatorSettings& now, ModType type) noexcept;
// A setting clamped to its range for the type; NaN is refused (false).
[[nodiscard]] bool clamp_modulator_setting(ModType type, std::size_t setting, float& value) noexcept;

struct ModAssignment {
    std::uint8_t modulator = 0; // 0..15 (M1..M16)
    ModAddress target{};
    // The range (ADR 0188): each -1..1 (clamped), TO below FROM allowed.
    // FROM = TO = 0 removes the assignment (assign), or drops it (a set).
    float from = 0.0f;
    float to = 0.25f;
    // SEL (ADR 0064, 0135, 0146): the target follows the selected track:
    // in a per-track domain (sound, MIDI FX, TRACK FX, channel, track
    // compressor) the track field is replaced by the selected track and the
    // domain, slot and parameter kept; the global domains (returns, master,
    // modulator settings) ignore it. Resolved once per block, at its start.
    // One assignment per (modulator, target, follow_selected).
    bool follow_selected = false;

    friend bool operator==(const ModAssignment&, const ModAssignment&) = default;
};

enum class ModResult : std::uint8_t {
    ok,
    invalid,    // a modulator out of range, a target not modulatable, a modulator's own setting, NaN
    full,       // 256 assignments: no room (the message is the UI's)
    not_found,  // remove: no such assignment
    queue_full, // Engine: the command could not be sent; nothing changed
};

// truncate (issue #139, restoring a set): keeps the first `count` assignments.
// master_range (issue #359, restoring a set): ModBank::old_master_range.
enum class ModOp : std::uint8_t { set_modulator, set_setting, assign, remove, clear, truncate, master_range };

// One change to the bank. Built by the Engine's modulation calls.
struct ModRequest {
    std::uint32_t serial = 0;
    ModOp op = ModOp::clear;
    std::uint8_t modulator = 0;
    std::uint8_t setting = 0;      // set_setting
    float value = 0.0f;            // set_setting
    ModulatorSettings settings{};  // set_modulator
    ModAssignment assignment{};    // assign; remove (modulator, target, follow_selected)
    std::uint16_t count = 0;       // truncate
    bool old_range = false;        // master_range
};

class ModBank {
public:
    // Applies `request` (as the Engine's calls describe it); false-y results
    // change nothing. `index` checks the targets.
    ModResult apply(const ModRequest& request, const ModParamIndex& index) noexcept;

    [[nodiscard]] const ModulatorSettings& modulator(std::size_t m) const noexcept { return settings_[m]; }
    [[nodiscard]] std::span<const ModAssignment> assignments() const noexcept { return {assignments_.data(), count_}; }
    [[nodiscard]] std::size_t assignment_count() const noexcept { return count_; }
    // The assignment's place in the table, or count when there is none.
    [[nodiscard]] std::size_t find(std::size_t m, const ModAddress& target, bool follow_selected) const noexcept;
    // Assignments of one modulator.
    [[nodiscard]] std::size_t targets_of(std::size_t m) const noexcept;
    // Issue #139: counts the requests that changed something (a setting,
    // an assignment); the same value again, or a refusal, doesn't count.
    [[nodiscard]] std::uint64_t changes() const noexcept { return changes_; }
    // Issue #359 (ADR 0381): the assignments on the master Level are a
    // set's from before ADR 0372 (old_master_level_spec). False again once
    // none is left: the next one takes the whole range.
    [[nodiscard]] bool old_master_range() const noexcept { return old_master_range_; }

private:
    // After assignments went.
    void check_master_range() noexcept;

    std::array<ModulatorSettings, modulator_count> settings_{};
    std::array<ModAssignment, mod_assignment_capacity> assignments_{};
    std::size_t count_ = 0;
    std::uint64_t changes_ = 0;
    bool old_master_range_ = false;
};

class ModMatrix {
public:
    // Control thread: the engine's track count (sizes the target lookup).
    void init(std::size_t track_count);
    // Control thread, not while rendering: the sub-block storage for
    // `max_block_size`, the bank as `bank` (the control thread's copy), the
    // modulators settled at their settings.
    void prepare(double sample_rate, std::uint32_t max_block_size, const ModBank& bank);

    [[nodiscard]] const ModParamIndex& index() const noexcept { return index_; }
    [[nodiscard]] const ModBank& bank() const noexcept { return bank_; }

    // Audio thread.
    // A request (from the Engine's side queue), applied where the block is:
    // a sub-block already evaluated keeps its sums; the change is heard from
    // the next one.
    void apply(const ModRequest& request) noexcept;
    // The start of an engine block of `frames` frames; `selected` resolves
    // SEL targets and SEL note tracks for this block (issue #118: a change
    // is followed here, mod_note_track_selected).
    void begin_block(std::uint32_t frames, std::size_t selected) noexcept;
    // Where the bar grid is at frame `frame` of this block (`grid` as the
    // clock gives it there): synced LFOs read the grid's beat at each
    // sub-block's first frame from it, up to the next beat boundary
    // exactly and past it at the tempo from that beat. The engine calls it
    // at the block's start and at each stretch's first frame, before that
    // frame's notes. At every block's start; the stretches only while
    // running().
    void set_time(std::uint32_t frame, const GridState& grid) noexcept;
    // A note of a track after its MIDI FX, at frame `frame` of this block
    // (the frame of the stretch being rendered). Cheap to skip when
    // !hears_notes().
    void note(const ModNote& note, std::uint32_t frame) noexcept;
    // A scene launch (a scene started) at frame `frame` of this block.
    void scene_launch(std::uint32_t frame) noexcept;
    // SCENE (issue #258, ADR 0303): the current scene (a SceneId; 0: none)
    // from frame `frame` of this block. SCENE modulators glide to its value
    // (or DEFAULT) over SMOOTH from that frame: heard from the first
    // sub-block that starts at or after it. The same scene again changes
    // nothing. prepare() starts with none.
    void scene_change(std::uint32_t scene, std::uint32_t frame) noexcept;
    [[nodiscard]] std::uint32_t scene() const noexcept { return scene_; }
    // The per-scene values for this block (the Engine acquires them at the
    // block's start); nullptr: every scene unset. Read only while rendering.
    void set_scene_table(const ModSceneTable* table) noexcept { scene_table_ = table; }
    // A track's channel pressure (0..1) / pitch bend (-1..1) at frame
    // `frame` of this block (issue #111: live input's, to the selected
    // track). Kept per track; NOTE modulators on AFTERTOUCH / PITCH follow.
    void pressure(std::uint32_t track, float value, std::uint32_t frame) noexcept;
    void bend(std::uint32_t track, float value, std::uint32_t frame) noexcept;
    // A modulator has a type (set_time is worth calling).
    [[nodiscard]] bool running() const noexcept { return running_; }
    // A modulator listens to notes (an LFO set to NOTE, an ENV set to NOTE,
    // a NOTE, a RANDOM set to NOTE: it hears note-offs too).
    [[nodiscard]] bool hears_notes() const noexcept { return hears_notes_; }
    // Evaluates every sub-block that starts before frame `to` (in this
    // block) and is not evaluated yet.
    void advance(std::uint32_t to) noexcept;
    // The end of the block (after the processors read offsets()).
    void end_block() noexcept;
    // This block's sums for the target with dense index `index`, one per
    // sub-block (evaluated ones), or nullptr when no assignment reaches it.
    [[nodiscard]] const float* offsets(std::size_t index) const noexcept
    {
        const std::int16_t s = slot_of_[index];
        return s < 0 ? nullptr : sums_.data() + static_cast<std::size_t>(s) * stride_;
    }
    // Every modulator's output in this block (issue #302, ADR 0348), as its
    // assignments hear it, assigned or not: outputs()[m * outputs_stride() + k]
    // for the evaluated sub-block k; -1 (rate_source_none) while it is OFF or
    // empty.
    [[nodiscard]] const float* outputs() const noexcept { return outputs_.data(); }
    [[nodiscard]] std::size_t outputs_stride() const noexcept { return stride_; }
    // Issue #304 (ADR 0348: the ARP's Velocity): the sum on `target` as it
    // is at frame `frame` itself, between two sub-blocks' first frames too
    // (a STEP's line inside a sub-block has passed at its own frame).
    // `frame` is the one being rendered: in the last sub-block evaluated, or
    // the first of the next one. Nothing moves: the modulators are run on
    // from where they are, and put back.
    [[nodiscard]] float sum_at(const ModAddress& target, std::uint32_t frame) noexcept;
    // Any target modulated in this block (else offsets() is nullptr for all).
    [[nodiscard]] bool any_target() const noexcept { return slot_count_ > 0; }
    [[nodiscard]] std::uint32_t sub_blocks() const noexcept { return sub_count_; }
    // The sub-blocks of this block evaluated so far (issue #114).
    [[nodiscard]] std::uint32_t evaluated() const noexcept { return evaluated_; }
    // The modulator's output (0..1) in the last evaluated sub-block, after
    // its GATE.
    [[nodiscard]] float output(std::size_t m) const noexcept { return state_[m].output(); }
    // Issue #303 (ADR 0348: the ARP's rate MOD): the modulators that are
    // high in the last evaluated sub-block (bit m): on, of a type that runs,
    // and their output at 50% or more.
    [[nodiscard]] std::uint32_t high() const noexcept { return high_; }
    // A STEP modulator's playing step (0..count-1) in the last evaluated
    // sub-block; -1 for other types and before its first sub-block.
    [[nodiscard]] int step_index(std::size_t m) const noexcept
    {
        return state_[m].type == ModType::step ? state_[m].stp_index : -1;
    }
    // A modulator's setting as it runs (issue #117): its own value, moved by
    // the sums other modulators put on it in the sub-block before the last
    // one evaluated (ADR 0145). A synced length is the one playing: a
    // modulated change still waiting for its line isn't in it (issue #300).
    [[nodiscard]] float effective_setting(std::size_t m, std::size_t setting) const noexcept
    {
        return eff_[m][setting];
    }
    // The synced length playing (issue #300): the index of the LFO's division,
    // STEP's length or RANDOM's division; -1 for the other types.
    [[nodiscard]] int length_index(std::size_t m) const noexcept
    {
        const std::size_t setting = modulator_length_setting(state_[m].type);
        return setting < mod_setting_count ? static_cast<int>(eff_[m][setting]) : -1;
    }
    // Readouts (issue #119, ADR 0147), after the block's last advance() and
    // before end_block(): the selected track of this block, whether a
    // modulator sounds (on, of a type that runs: its assignments add), and
    // the target slot (0..255) assignment `i` (bank order) reaches in this
    // block (-1: none: an address that does not exist here, or the
    // assignments changed since), and a slot's sums, one per sub-block.
    [[nodiscard]] std::size_t selected() const noexcept { return selected_; }
    [[nodiscard]] bool sounding(std::size_t m) const noexcept { return state_[m].sounding; }
    [[nodiscard]] int assignment_slot(std::size_t i) const noexcept
    {
        return dirty_ || i >= bank_.assignment_count() ? -1 : slot_of_assignment_[i];
    }
    [[nodiscard]] const float* slot_sums(int slot) const noexcept
    {
        return sums_.data() + static_cast<std::size_t>(slot) * stride_;
    }

private:
    using Values = std::array<float, mod_setting_count>;
    // The settings a modulator runs on (issue #117): eff_, the bank's with
    // the sums of modulator-setting targets applied.
    [[nodiscard]] const Values& values(std::size_t m) const noexcept { return eff_[m]; }
    // eff_[m] worked out again from the bank and set_sum_[m]; true if it
    // moved. A synced length that waits for its line (issue #300) goes to
    // State::length_next instead, unless `length_now` (the player's change).
    bool update_effective(std::size_t m, bool length_now) noexcept;
    // Issue #300: run() on the grid, before the length is read. Lands
    // length_next if it is due at this sub-block's first frame (grid beat
    // `beat`; the lines count from `origin`, `line` beats apart: the shorter
    // of the two lengths). True if it landed, `after` being the frames since
    // the line.
    bool land_length(std::size_t m, double beat, double origin, double line, double& after) noexcept;
    // Issue #441 (ADR 0464): whether MACRO `m` reads an input (A not KNOB,
    // or a B), and its result now (0..1) with its polarity; the simple
    // target (KNOB, INV) otherwise.
    [[nodiscard]] bool macro_reads(std::size_t m) const noexcept;
    [[nodiscard]] float macro_result(std::size_t m, bool& bi) const noexcept;
    // A MACRO's glide to `target` over its SMOOTH (from the next sub-block).
    void macro_to(std::size_t m, float target) noexcept;

    // A GATE at work (issue #298): the zone, the output, and the glide into
    // the zone: from `from` over `length` frames, `t` frames into it at the
    // next sub-block's first frame.
    struct Gate {
        GateZone zone = GateZone::pass;
        bool fresh = true; // no sub-block yet: the first value lands at once
        float out = 0.0f;
        double from = 0.0;
        double length = 0.0;
        double t = 0.0;
    };

    struct State {
        // What the assignments and the readouts get (`out` is the type's own).
        [[nodiscard]] float output() const noexcept { return gate_on ? gate.out : out; }
        // The gate to go on from when it is turned on: `out` passing, if it was off.
        [[nodiscard]] Gate gate_now() const noexcept
        {
            Gate g = gate;
            if (!gate_on) {
                g = Gate{};
                g.fresh = false;
                g.out = out;
            }
            return g;
        }

        float out = 0.0f; // the type's output, before the gate
        float target = 0.0f;
        float step = 0.0f;
        std::uint32_t left = 0; // frames still to glide
        // Issue #441: the output is BI (a BI LFO, RANDOM, STEP; a MACRO with a
        // BI result), and a MACRO with inputs lands its first result at once.
        bool bi = false;
        bool macro_jump = false;
        ModType type = ModType::none;
        bool sounding = false; // on, and of a type that runs: its assignments add
        bool gate_on = false;
        Gate gate;
        // A synced length (issue #300): the index the sums ask for, which
        // waits for its line while it isn't the one playing (eff_), and
        // whether it moved since the last sub-block.
        float length_next = 0.0f;
        bool length_moved = false;
        // LFO (#109): FREE's position in cycles at the next sub-block's first
        // frame (unbounded: its whole part counts cycles for S&H), and a
        // synced LFO's anchor beat (0, the grid's origin, until a restart).
        double position = 0.0;
        double anchor_beat = 0.0;
        LfoRetrigger retrigger = LfoRetrigger::free;
        // ENV (#110): the run since its last trigger. env_t is the frames
        // since the trigger at the next sub-block's first frame; the stage
        // times (frames) latch at the trigger, the release at the note-off.
        double env_t = 0.0;
        double env_from = 0.0;   // the level the trigger started from
        double env_peak = 0.0;
        double env_attack = 0.0; // from env_from to the peak
        double env_decay = 0.0;
        double env_release = 0.0;
        double env_release_at = 0.0; // frames since the trigger
        double env_release_level = 0.0;
        double env_span = 0.0;   // GRID: the last sub-block's frames
        double env_beat = 0.0;   // GRID: the beat at its first frame, from env_origin
        double env_origin = 0.0; // GRID: the meter anchor env_beat counts from (ADR 0327)
        std::int64_t env_half = 0; // GRID: the half-period the grid was in
        std::array<std::uint64_t, 2> env_held{}; // NOTE: pitches held on the track
        bool env_active = false;
        bool env_ad = false;
        bool env_released = false;
        bool env_synced = false; // GRID: env_half is known
        EnvTrigger env_trigger = EnvTrigger::note;
        // NOTE (#111): the glide, from note_from to note_to over note_glide
        // frames, note_t frames into it at the next sub-block's first frame.
        // The held notes in note-on order (latest last) with their
        // velocities; the last one let go for HOLD.
        double note_t = 0.0;
        double note_from = 0.0;
        double note_to = 0.0;
        double note_glide = 0.0;
        std::array<std::uint8_t, 128> note_order{};
        std::array<float, 128> note_velocity{};
        std::uint32_t note_count = 0;
        std::uint8_t note_last_pitch = 0;
        float note_last_velocity = 0.0f;
        bool note_has_last = false;
        std::uint32_t note_track = 0;
        // RANDOM (#112): glides on the NOTE fields above (note_t, note_from,
        // note_to, note_glide; note_level). The note-ons counted (NOTE), the
        // grid's period number and the beat at the last sub-block's first
        // frame (GRID), and the settings a change is detected against.
        std::uint64_t rnd_count = 0;
        std::int64_t rnd_period = 0;
        double rnd_beat = 0.0;
        double rnd_span = 0.0;
        double rnd_origin = 0.0; // GRID: the meter anchor rnd_beat counts from (ADR 0327)
        std::uint32_t rnd_seed = 0;
        std::uint32_t rnd_division = 0;
        std::uint32_t rnd_track = 0;
        RandomTrigger rnd_trigger = RandomTrigger::grid;
        bool rnd_synced = false; // GRID: rnd_period is known
        bool rnd_jump = false;   // GRID: the first value lands without a glide
        // STEP (#113): glides on the NOTE fields too. The step number counted
        // from the anchor (unbounded; the playing step is it mod count) and
        // the beat from the anchor at the last sub-block's first frame.
        std::int64_t stp_period = 0;
        double stp_beat = 0.0;
        double stp_span = 0.0;
        double stp_origin = 0.0; // what stp_beat counts from: the anchor or the meter's (ADR 0327)
        int stp_index = -1;
        StepRetrigger stp_retrigger = StepRetrigger::free;
        bool stp_synced = false; // stp_period is known
        bool stp_dirty = false;  // a setting changed: check the value again
        bool stp_jump = false;   // the first value lands without a glide
    };
    // A note_track setting's track: the selected one for SEL (issue #118).
    [[nodiscard]] std::uint32_t heard_track(float setting) const noexcept;
    void follow_selection() noexcept;         // issue #118: SEL note tracks move to selected_
    void settle(std::size_t m) noexcept;      // jumps to its settings
    void configure(std::size_t m) noexcept;   // follows a change of its settings (glides)
    void refresh() noexcept;                  // running_, hears_notes_
    void restart(std::size_t m, std::uint32_t frame) noexcept; // an LFO restarts at `frame`
    void run(std::size_t m, std::uint32_t start, std::uint32_t frames) noexcept;
    void run_gate(std::size_t m, std::uint32_t frames) noexcept; // after run(), with the gate on
    // ENV: a trigger / release `after` frames before the next sub-block's
    // first frame (or, from run(), before the sub-block being run).
    void env_start(std::size_t m, double after, float velocity) noexcept;
    void env_stop(std::size_t m, double after) noexcept;
    void env_grid(std::size_t m, std::uint32_t start) noexcept;
    [[nodiscard]] double env_level(std::size_t m, double t) const noexcept;
    // NOTE: the glide's value `t` frames into it; a new value to glide to,
    // worked out from the held notes / the track's pressure and bend, from
    // `after` frames before the next sub-block's first frame.
    [[nodiscard]] double note_level(std::size_t m, double t) const noexcept;
    void note_retarget(std::size_t m, double after) noexcept;
    // RANDOM: a glide to `target` from `after` frames before the next
    // sub-block's first frame (from run(): before the sub-block being run);
    // GRID's boundary check at a sub-block's first frame.
    void random_glide(std::size_t m, double after, double target) noexcept;
    void random_grid(std::size_t m, std::uint32_t start) noexcept;
    // STEP: the glide, the step check at a sub-block's first frame, the
    // playing step's value.
    void step_glide(std::size_t m, double after, double target) noexcept;
    void step_grid(std::size_t m, std::uint32_t start) noexcept;
    [[nodiscard]] double step_value(std::size_t m, std::int64_t period) const noexcept;
    // SCENE: the value it heads for now (the current scene's, else DEFAULT),
    // and a glide there from `after` frames before the next sub-block's
    // first frame (glides on the NOTE fields).
    [[nodiscard]] double scene_target(std::size_t m) const noexcept;
    void scene_glide(std::size_t m, double after, double target) noexcept;
    [[nodiscard]] double after_frame(std::uint32_t frame) const noexcept;
    [[nodiscard]] double beat_at(std::uint32_t frame) const noexcept;
    // ADR 0327: the meter anchor and the beats per bar at grid beat `beat`
    // (a new meter from its bar line on, if it starts within this stretch).
    [[nodiscard]] double meter_at(double beat) const noexcept;
    [[nodiscard]] std::uint32_t beats_per_bar_at(double beat) const noexcept;
    [[nodiscard]] float output_at(std::size_t m, std::uint32_t frame) noexcept; // sum_at(), one modulator
    void resolve() noexcept;                  // assignments -> target slots for this block
    void evaluate(std::uint32_t k) noexcept;  // sub-block k
    void apply_setting_sums() noexcept;       // issue #117: the last sub-block's sums on modulator settings
    void collect_setting_sums(std::uint32_t k) noexcept;

    ModParamIndex index_;
    ModBank bank_;
    std::array<State, modulator_count> state_{};
    // Issue #117: the settings each modulator runs on, the sums of the last
    // sub-block evaluated on each setting (applied from the next one), the
    // modulators those sums reach (now or in the sub-block before: a bit
    // each), and this block's target slots in the modulator domain.
    std::array<Values, modulator_count> eff_{};
    std::array<Values, modulator_count> set_sum_{};
    std::uint32_t set_mask_ = 0;
    std::uint32_t set_update_ = 0; // the modulators to work out again at the next sub-block
    bool set_pending_ = false; // set_sum_ changed: apply at the next sub-block
    std::array<std::int16_t, mod_assignment_capacity> set_slot_{};
    std::size_t set_slot_count_ = 0;
    double sample_rate_ = 48000.0;

    // Target slots of this block: slot_of_[dense] (-1: none), the dense
    // index of each slot, each slot's sums (stride_ sub-blocks).
    std::vector<std::int16_t> slot_of_;
    std::array<std::uint32_t, mod_assignment_capacity> slot_index_{};
    std::array<std::int16_t, mod_assignment_capacity> slot_of_assignment_{};
    std::vector<float> sums_;
    std::vector<float> outputs_; // issue #302: modulator_count x stride_
    // Each track's channel pressure (0..1) and pitch bend (-1..1), as last
    // heard (issue #111).
    std::vector<float> pressure_;
    std::vector<float> bend_;
    std::size_t stride_ = 0;
    std::size_t slot_count_ = 0;
    std::uint32_t frames_ = 0;
    std::uint32_t sub_count_ = 0;
    std::uint32_t evaluated_ = 0; // sub-blocks done in this block
    std::uint32_t high_ = 0;      // issue #303
    std::uint32_t last_span_ = mod_sub_block; // the last evaluated sub-block's frames (the gates' glides)
    // Issue #300: the grid's beat at the first frames of the last two
    // sub-blocks evaluated (the latest first; beats_known_ of them) and the
    // frames of the one before the last.
    std::array<double, 2> beats_{};
    std::uint32_t beats_known_ = 0;
    std::uint32_t span_before_ = mod_sub_block;
    std::size_t selected_ = 0;
    bool dirty_ = true;           // the assignments changed: resolve again
    bool running_ = false;        // a modulator has a type: something to evaluate
    bool hears_notes_ = false;
    // SCENE (issue #258): the current scene (0: none) and this block's table.
    std::uint32_t scene_ = 0;
    const ModSceneTable* scene_table_ = nullptr;

    // The grid as set_time() gave it: the beat at time_frame_, linear up to
    // the next boundary (time_to_next_ frames on, beat time_next_beat_),
    // then time_after_ beats a frame.
    std::uint32_t time_frame_ = 0;
    double time_beat_ = 0.0;
    double time_slope_ = 0.0;
    double time_to_next_ = 0.0;
    double time_next_beat_ = 0.0;
    double time_after_ = 0.0;
    std::uint32_t beats_per_bar_ = 4;
    // The meter anchor (ADR 0327): where the current meter started; and the
    // bar line where a new meter starts, if that is the next boundary
    // (time_meter_next_; -1: none), with its beats per bar.
    double time_meter_ = 0.0;
    double time_meter_next_ = -1.0;
    std::uint32_t beats_per_bar_next_ = 4;
};

} // namespace pun::engine
