// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Audio effects for the TRACK FX chain (issue #42, ADR 0060): the interface
// every effect type implements, the effect types, and the pass-through test
// effect. The chain that runs them is fx_chain.hpp.
//
// Threads:
//   - prepare() runs off the audio thread (it may allocate the effect's
//     state, sized for the rate and the largest block);
//   - everything else is audio-thread code and follows the real-time rules
//     (ADR 0003): no allocation, locks, I/O or waiting, bounded work.
//
// Per block the chain calls set_params() with the effect's parameter set
// (read once at block start: where modulation, ADR 0064, will add to it),
// then process() on the track's bus, in place. An effect smooths its own
// parameter moves. tail_frames() says how long the effect keeps sounding
// after its input falls silent, so the chain knows when it may stop
// running it on a silent bus.

#include <pun/engine/mod_params.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace pun::engine {

// The parameters of one effect, by index; what each index means is the
// type's (see default_effect_params). Continuous values, set any thread.
inline constexpr std::size_t effect_param_count = 8;
struct EffectParams {
    std::array<float, effect_param_count> values{};
};

enum class EffectType : std::uint8_t {
    none = 0,          // an empty slot
    pass_through = 1,  // the test effect (below)
    tremolo = 2,       // issue #43 (TremoloEffect below)
    distortion = 3,    // issue #44 (DistortionEffect below)
    bitcrusher = 4,    // issue #45 (BitcrusherEffect below)
    filter = 5,        // issue #46 (FilterEffect below)
    lofi = 6,          // issue #192 (LofiEffect below)
    autopan = 7,       // issue #214 (AutopanEffect below)
    delay = 8,         // issue #217 (DelayEffect, delay_effect.hpp)
    reverb = 9,        // issue #218 (ReverbEffect below)
    eq = 10,           // issue #227 (EqEffect below)
    comp = 11,         // issue #255 (CompEffect, comp_effect.hpp)
    gate = 12,         // issue #335 (GateEffect, gate_effect.hpp)
    chop = 13,         // issue #337 (ChopEffect, chop_effect.hpp)
};

// The grid inside an engine block (issue #337): from `frame` (of the block)
// to the next segment's, the beats run in a straight line. A segment starts at
// the block's first frame and at each beat in it, where the tempo, the meter
// and the transport may change. `origin`: the grid beat (a bar line) patterns
// count from, the later of EffectTime's meter_beat and play_beat there.
struct BeatSegment {
    std::uint32_t frame = 0;
    double beat = 0.0;            // the grid beat at `frame`
    double beats_per_frame = 0.0;
    std::uint32_t beats_per_bar = 4;
    double origin = 0.0;
};

// The bar grid's time over one block (issue #43, ADR 0061: the grid is the
// one source of musical time, and runs while the transport is stopped).
// Synced effects follow it, so they stay phase-locked to the bar.
struct EffectTime {
    double beat_position = 0.0;   // grid beat at the block's first frame
    double beats_per_frame = 0.0; // grid beats per frame over the block
    // Issue #217: the transport plays over the block (DELAY's and REVERB's,
    // #218, Tail on Stop acts on its fall). Effects that don't care ignore it.
    bool playing = false;
    // The meter (ADR 0323): beats per bar, for rates in bars, and the grid
    // beat (a bar line) where it started, so bar-long cycles meet its bar lines.
    std::uint32_t beats_per_bar = 4;
    double meter_beat = 0.0;
    // Issue #337: the grid beat (a bar line) the transport last started on; it
    // stays when the transport stops. 0 before the first start.
    double play_beat = 0.0;
    // Issue #337 (CHOP): the same time exactly, beat by beat, over the engine's
    // block; the call's first frame is `offset` in it. Not owned, valid for
    // the calls of this block. None: the line above.
    const BeatSegment* segments = nullptr;
    std::uint32_t segment_count = 0;
    std::uint32_t offset = 0;
};

// The read-out of an effect that plays steps (issue #337: CHOP).
struct FxPlayingStep {
    std::int8_t step = -1;   // 0..15, or -1: none (another type, an empty slot, OFF)
    std::uint16_t steps = 0; // the pattern it plays, bit k = step k + 1, set = on (with modulation)
};

[[nodiscard]] bool valid_effect_type(EffectType type) noexcept;
[[nodiscard]] const char* effect_type_name(EffectType type) noexcept;
// A new effect's parameters.
[[nodiscard]] EffectParams default_effect_params(EffectType type) noexcept;
// A new effect's slot Mix (issue #217, ADR 0245): 1 (wet), except for the
// types whose Mix is a dry / wet balance (DELAY 0.3, REVERB 0.25: #218).
[[nodiscard]] float default_effect_mix(EffectType type) noexcept;
// Modulation (issue #115, ADR 0143): the range and curve of parameter
// `index` of `type`, matching its TRACK FX tile's 0..1, or nullptr when it
// is not modulatable (a choice, a switch, unused). Mix is fx_mix_spec.
[[nodiscard]] const ModParamSpec* effect_mod_spec(EffectType type, std::size_t index) noexcept;

// The KEY of an effect that listens to one (COMP: ADR 0300; GATE: ADR 0368):
// a choice parameter, 0 SELF (the slot's own input), 1..16 the track number
// (T1..T16, the track index + 1) and, for GATE only, 17 DRY: the track's own
// signal before its TRACK FX (the chain's input, ADR 0383).
inline constexpr int fx_key_self = 0;
inline constexpr int fx_key_tracks = 16; // the keyable tracks, T1..T16
inline constexpr int fx_key_dry = 17;
// The types that have a KEY, and the index of its parameter (the same for all).
[[nodiscard]] bool effect_has_key(EffectType type) noexcept;
inline constexpr std::size_t fx_key_param = 6;
// The KEY a parameter value means for `type`: rounded and clamped to its
// choices; SELF for NaN and for types without a KEY.
[[nodiscard]] int effect_key_source(EffectType type, float value) noexcept;

// Rate MOD (issue #302, ADR 0348): an effect whose rate_mode is MOD follows a
// modulator's output instead of its own cycle. Which one (M1..M16) is the
// slot's rate source (FxUnit::rate_source), beside the parameters: a choice,
// never a modulation target.
// The types that have it: TREMOLO and AUTOPAN.
[[nodiscard]] bool effect_has_rate_source(EffectType type) noexcept;
inline constexpr std::size_t rate_source_count = modulator_mod_slots; // M1..M16
// A source's values come one per this many frames (mod_sub_block).
inline constexpr std::uint32_t rate_source_span = 32;
// (rate_source_none, mod_params.hpp: the source is empty or OFF.)

// A source's output per frame, without steps: each new value is reached
// linearly over rate_source_span frames from where the line is, so whole
// sub-blocks join up (32 frames late) and short ones don't jump.
class RateFollower {
public:
    // Not following: the next value is taken at once (the effect's slew
    // limit softens the jump).
    void stop() noexcept { following_ = false; }
    void go(float target) noexcept
    {
        if (!following_) {
            following_ = true;
            value_ = target;
            target_ = target;
            left_ = 0;
        } else if (target != target_) {
            target_ = target;
            step_ = (target - value_) / static_cast<float>(rate_source_span);
            left_ = rate_source_span;
        }
    }
    [[nodiscard]] float next() noexcept
    {
        if (left_ > 0) {
            --left_;
            value_ = left_ > 0 ? value_ + step_ : target_; // lands exactly
        }
        return value_;
    }

private:
    float value_ = 0.0f;
    float target_ = 0.0f;
    float step_ = 0.0f;
    std::uint32_t left_ = 0;
    bool following_ = false;
};

class Effect {
public:
    // tail_frames(): the effect may sound for ever after its input stops
    // (the chain runs it on every block).
    static constexpr std::uint32_t endless_tail = 0xFFFFFFFFu;

    virtual ~Effect() = default;

    // Off the audio thread, never while process() runs. Sizes the state
    // for `sample_rate` and blocks of up to `max_block` frames, and resets.
    virtual void prepare(double sample_rate, std::uint32_t max_block) = 0;

    // Audio thread. Clears the state (silence, phases to their start).
    virtual void reset() noexcept = 0;
    // Audio thread, once per block before process().
    virtual void set_params(const EffectParams& params) noexcept = 0;
    // Audio thread, once per block before process() (and before restart()):
    // the grid's time for this block. Effects that don't sync ignore it.
    virtual void set_time(const EffectTime& /*time*/) noexcept {}
    // Audio thread: a scene launch (ADR 0060's On Scene Launch). An effect
    // with a phase may restart it from the current block's start; others
    // ignore it.
    virtual void restart() noexcept {}
    // Control side, before the effect runs (FxChain seeds both instances of
    // a unit as it makes them, from the track and the slot): the seed of the
    // effect's random sources, used from now on and by every reset().
    // Effects without random sources ignore it (issue #192).
    virtual void seed(std::uint64_t /*value*/) noexcept {}
    // Audio thread: `frames` (<= max_block) frames, in place.
    virtual void process(float* left, float* right, std::uint32_t frames) noexcept = 0;
    // A phase-matched dry (issue #63). An effect whose wet path shifts the
    // phase (filters, oversampling) combs against the plain dry signal at a
    // partial Mix. Such an effect says so here (constant for the type), and
    // gives the chain a dry signal through the same phase shift:
    // process_with_dry() is process(), plus `dry_left` / `dry_right` (a copy
    // of the input, `frames` long) run in place through the wet path's
    // linear part without the effect's sound, in the same pass. The chain
    // calls it only while a Mix below 1 needs the dry side, and crossfades
    // from the plain dry to this one where the unit starts and stops. The
    // dry path's state starts from silence when it was not run on the
    // previous block. Effects without phase shift keep the defaults (the
    // chain uses the plain dry, at no cost).
    [[nodiscard]] virtual bool has_dry_path() const noexcept { return false; }
    virtual void process_with_dry(float* left, float* right, float* /*dry_left*/, float* /*dry_right*/,
                                  std::uint32_t frames) noexcept
    {
        process(left, right, frames);
    }
    // Audio thread: frames the output may still sound after the input falls
    // silent (0: silence in, silence out), or endless_tail.
    [[nodiscard]] virtual std::uint32_t tail_frames() const noexcept = 0;
    // Audio thread: takes the state of `other`, an instance of the same type
    // prepared the same way (a move crossfade starts the second instance
    // from where the first one is).
    virtual void copy_state_from(const Effect& other) noexcept = 0;
    // A side-chain key (issue #255, ADR 0300). Audio thread, before a
    // process() call: the key signal for that call only, `frames` long as
    // process()'s, or nullptr for the effect's own input (SELF, the default
    // each call). The buffers stay the caller's and must stay valid through
    // that call. Effects without a key ignore it.
    virtual void set_key(const float* /*left*/, const float* /*right*/) noexcept {}
    // The KEY of the last set_params (fx_key_*); SELF for effects without one.
    [[nodiscard]] virtual int key_in_use() const noexcept { return fx_key_self; }
    // Rate MOD (issue #302, ADR 0348). Audio thread, before a process() call,
    // for that call only (as set_key): the rate source's outputs, one per
    // rate_source_span frames from the call's first frame (0..1, or
    // rate_source_none). Without it there is no movement. Effects without a
    // rate source ignore it.
    virtual void set_rate_source(const float* /*outputs*/) noexcept {}
    // A gain-reduction meter (issue #255: COMP; #335: GATE). Audio thread, at the end of
    // a meter window: the window's largest reduction and the reduction now,
    // in dB (>= 0; 0 below comp_gr_meter_floor_db), and the next window
    // starts. False for effects that have none.
    virtual bool take_gr_meter(float& /*max_db*/, float& /*now_db*/) noexcept { return false; }
    // Audio thread (issue #335): a GATE that is open now (attacking, open or
    // holding). False for the others.
    [[nodiscard]] virtual bool gate_open() const noexcept { return false; }
    // Audio thread (issue #337): the step a CHOP played at the last frame
    // processed. None for the others.
    [[nodiscard]] virtual FxPlayingStep playing_step() const noexcept { return {}; }
};

// Off the audio thread: a new, unprepared effect of `type` (nullptr for
// none or an unknown type).
[[nodiscard]] std::unique_ptr<Effect> make_effect(EffectType type);

// The test effect (EffectType::pass_through). With its default parameters it
// leaves the signal exactly as it is (bit-exact). Parameters:
//   0 gain   (default 1)  out = in * gain + offset
//   1 offset (default 0)  a DC added after the gain (tells orders apart)
//   2 tail_ms (default 0) what tail_frames() reports (no sound of its own)
// State: the frames it has processed (reset() clears it, copy_state_from
// copies it), so tests can see which instance ran.
class PassThroughEffect final : public Effect {
public:
    static constexpr std::size_t gain = 0;
    static constexpr std::size_t offset = 1;
    static constexpr std::size_t tail_ms = 2;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override { frames_ = 0; }
    void set_params(const EffectParams& params) noexcept override;
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override { return tail_frames_; }
    void copy_state_from(const Effect& other) noexcept override;

    [[nodiscard]] std::uint64_t frames_processed() const noexcept { return frames_; }

private:
    double rate_ = 48000.0;
    float gain_ = 1.0f;
    float offset_ = 0.0f;
    std::uint32_t tail_frames_ = 0;
    std::uint64_t frames_ = 0;
};

// TREMOLO (issue #43, ADR 0060): the level rises and falls with an LFO.
//   gain = 1 - depth * (1 - level(phase)),  level 0..1 (1 = full level).
// Parameters (EffectParams indices; the slot's Mix is the chain's):
//   0 rate_mode        0 synced (default), 1 FREE, 2 MOD (below)
//   1 division         0..4: 1/2, 1/4, 1/8 (default), 1/16, 1/32 (of a whole
//                      note; a grid beat is a quarter note)
//   2 feel             0 straight (default), 1 triplet (x 2/3), 2 dotted (x 3/2)
//   3 free_hz          FREE rate, 0.10..20.00 Hz (default 4)
//   4 depth            0..1 (default 0.5); 0 is bit-exact pass-through
//   5 shape            0 SINE (default), 1 TRIANGLE, 2 SQUARE, 3 SAW UP, 4 SAW DOWN
//   6 stereo_phase     the right side's phase lead, 0..180 degrees (default 0)
//   7 on_scene_launch  1 restart() restarts the phase (default), 0 ignores it
// Out-of-range values are clamped (indices rounded); NaN keeps the default.
//
// Synced: the phase is (grid beat - anchor) / cycle beats, from the grid's
// position each block (set_time), so it is locked to the bar, also while
// the transport is stopped. The anchor is the grid's origin (beat 0: on
// the bar lines) until restart() moves it to the block it is called in.
// FREE: the phase runs on its own at free_hz; restart() sets it to 0.
// Phase 0 is full level for SINE, TRIANGLE and SQUARE (on the beat), the
// bottom of SAW UP and the top of SAW DOWN.
//
// No clicks: the gain moves at most a full swing per 2 ms (a slew limit),
// which softens the edges of SQUARE and the SAWs and any jump from a
// changed rate, shape or restart; SINE and TRIANGLE stay below it up to
// 20 Hz at full depth, so they follow their shape exactly. Depth ramps
// linearly over each block.
//
// MOD (issue #302, ADR 0348): the level is the rate source's output
// (set_rate_source, RateFollower), the same on both sides; no source is full
// level. Division, feel, free_hz, shape, stereo_phase and on_scene_launch do
// nothing. FREE's phase waits meanwhile; a restart still moves the cycle
// that SYNC and FREE go back to.
class TremoloEffect final : public Effect {
public:
    static constexpr std::size_t rate_mode = 0;
    static constexpr std::size_t division = 1;
    static constexpr std::size_t feel = 2;
    static constexpr std::size_t free_hz = 3;
    static constexpr std::size_t depth = 4;
    static constexpr std::size_t shape = 5;
    static constexpr std::size_t stereo_phase = 6;
    static constexpr std::size_t on_scene_launch = 7;

    static constexpr int rate_mod = 2; // rate_mode's MOD
    static constexpr int rate_mode_count = 3;
    static constexpr int division_count = 5;
    static constexpr int feel_count = 3;
    enum Shape : int { sine = 0, triangle = 1, square = 2, saw_up = 3, saw_down = 4 };
    static constexpr int shape_count = 5;
    static constexpr float min_hz = 0.1f;
    static constexpr float max_hz = 20.0f;
    static constexpr float max_stereo_degrees = 180.0f;
    static constexpr double edge_seconds = 0.002; // the slew limit: a full swing per 2 ms

    // One cycle, in grid beats (quarter notes), of a division and feel.
    [[nodiscard]] static double cycle_beats(int division_index, int feel_index) noexcept;
    // The shape's level at `phase` (0..1): 0..1, 1 = full level (unsoftened).
    [[nodiscard]] static float level(int shape_index, double phase) noexcept;
    // A division and feel as text ("1/8", "1/8T", "1/8D").
    [[nodiscard]] static const char* division_name(int division_index, int feel_index) noexcept;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override;
    void set_params(const EffectParams& params) noexcept override;
    void set_time(const EffectTime& time) noexcept override { time_ = time; }
    void restart() noexcept override;
    void set_rate_source(const float* outputs) noexcept override { source_ = outputs; }
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override { return 0; }
    void copy_state_from(const Effect& other) noexcept override;

    // Tests: where the phase is anchored (synced), and the FREE phase.
    [[nodiscard]] double anchor_beat() const noexcept { return anchor_beat_; }
    [[nodiscard]] double free_phase() const noexcept { return free_phase_; }

private:
    void follow(const float* source, float* left, float* right, std::uint32_t frames) noexcept; // MOD's process()

    double rate_ = 48000.0;
    float max_step_ = 1.0f / 96.0f; // the slew limit per frame
    const float* source_ = nullptr; // MOD: the next process() call's (issue #302)

    // Parameters (set_params).
    bool free_ = false;
    bool mod_ = false;
    double cycle_beats_ = 0.5;
    double hz_ = 4.0;
    float depth_target_ = 0.5f;
    int shape_ = sine;
    double stereo_ = 0.0; // the right side's lead, in cycles (0..0.5)
    bool retrigger_ = true;
    EffectTime time_{};

    // State.
    float depth_ = 0.0f;       // where the depth ramp is
    double anchor_beat_ = 0.0; // synced: the grid beat of phase 0
    double free_phase_ = 0.0;  // FREE: the phase at the next frame
    float gain_[2] = {1.0f, 1.0f};
    bool primed_ = false;      // gain_ follows the shape (false after reset: jump to it)
    RateFollower follower_;    // MOD
};


// DISTORTION (issue #44, ADR 0060): a waveshaper, 4x oversampled, with a
// tone low-pass after it and Auto Gain.
//   out = Output * AutoGain * tone_lp( shape(Drive * in) )
// Parameters (EffectParams indices; the slot's Mix is the chain's):
//   0 drive      0..48 dB of gain into the shaper (default 12)
//   1 tone       0..1: the low-pass after the shaper, 500 Hz * 40^tone, so
//                0 = 500 Hz, 1 = 20 kHz (default 0.8, about 9.6 kHz). Over
//                the top 5% (0.95..1, from 16.6 kHz) the low-pass's output
//                is crossfaded into its input (tone_open(), a smoothstep),
//                so Tone 1 is no low-pass at all (issue #70)
//   2 type       0 SOFT (default), 1 HARD, 2 FOLD (see shape())
//   3 auto_gain  1 on (default), 0 off
//   4 output     -24..+12 dB (default 0)
//   5..7         unused
// Out-of-range values are clamped (indices rounded); NaN keeps the default.
//
// Oversampling: 4x, two cascaded polyphase IIR halfband stages (allpass
// pairs; 8 coefficients 48 -> 96 kHz, 4 coefficients 96 -> 192 kHz), up
// before the shaper and down after it, frame by frame (no oversampling
// buffers). IIR: no latency to report or compensate, but a phase delay of
// about 4 frames at low frequencies (0.09 ms at 48 kHz). Against the plain
// dry signal a Mix between 0 and 1 would comb from about 5 kHz up, so the
// effect has a dry path (issue #63): process_with_dry() runs the dry through
// the same up / down halfbands (no Drive, no shaper, no Tone), with their
// own state.
//
// Auto Gain: an RMS-ratio follower. The input and the shaped signal each go
// through the Tone low-pass, their powers are followed with the same
// one-pole (50 ms, stereo-linked), and the gain is sqrt(P_in / P_shaped),
// clamped to -60..+12 dB. So the output's RMS stays at the clean signal's
// (the input through Tone alone) whatever the Drive and Type; Tone and
// Output stay controls of their own. In silence (input power below
// -140 dB) the gain holds.
//
// No clicks: Drive, Output, Tone and Auto Gain on / off ramp linearly over
// each block; a Type change crossfades the two shapers over 5 ms.
class DistortionEffect final : public Effect {
public:
    static constexpr std::size_t drive = 0;
    static constexpr std::size_t tone = 1;
    static constexpr std::size_t type = 2;
    static constexpr std::size_t auto_gain = 3;
    static constexpr std::size_t output = 4;

    enum Type : int { soft = 0, hard = 1, fold = 2 };
    static constexpr int type_count = 3;
    static constexpr float max_drive_db = 48.0f;
    static constexpr float min_output_db = -24.0f;
    static constexpr float max_output_db = 12.0f;
    static constexpr float min_tone_hz = 500.0f;
    static constexpr float max_tone_hz = 20000.0f;
    static constexpr float tone_open_from = 0.95f; // Tone opens fully over 0.95..1
    static constexpr int oversampling = 4;
    static constexpr double auto_gain_seconds = 0.05;   // the followers' time constant
    static constexpr double type_fade_seconds = 0.005;  // a Type change's crossfade
    static constexpr float min_auto_gain_db = -60.0f;
    static constexpr float max_auto_gain_db = 12.0f;
    static constexpr int stage1_coefs = 8; // 48 -> 96 kHz halfband
    static constexpr int stage2_coefs = 4; // 96 -> 192 kHz halfband

    // The transfer curve (memoryless, odd, slope 1 at 0):
    //   SOFT  x (27 + x^2) / (27 + 9 x^2) for |x| < 3 (a tanh-like Pade curve,
    //         smooth into the ceiling), +-1 beyond;
    //   HARD  x clamped to -1..1;
    //   FOLD  a triangle fold: rises to 1 at x = 1, falls back through 0 at
    //         x = 2 to -1 at x = 3, and so on (period 4).
    [[nodiscard]] static float shape(int type_index, float x) noexcept;
    [[nodiscard]] static float tone_hz(float tone_value) noexcept;
    // How far Tone bypasses its low-pass: 0 up to tone_open_from, rising
    // smoothly (a smoothstep) to 1 at Tone 1. out = lp + open * (in - lp).
    [[nodiscard]] static float tone_open(float tone_value) noexcept;
    [[nodiscard]] static const char* type_name(int type_index) noexcept;
    // The polyphase halfband's allpass coefficients (Valenzuela-Constantinides
    // elliptic design, as in Laurent de Soras' HIIR): `count` coefficients
    // for a transition band of `transition` (relative to the doubled rate).
    static void design_halfband(float* coefs, int count, double transition) noexcept;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override;
    void set_params(const EffectParams& params) noexcept override;
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    [[nodiscard]] bool has_dry_path() const noexcept override { return true; }
    void process_with_dry(float* left, float* right, float* dry_left, float* dry_right,
                          std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override { return tail_frames_; }
    void copy_state_from(const Effect& other) noexcept override;

    // Tests: Auto Gain's current gain (linear).
    [[nodiscard]] float auto_gain_value() const noexcept { return state_.auto_gain; }

private:
    template <int N>
    struct Allpasses { // one polyphase halfband's state, per channel
        float x[2][N]{};
        float y[2][N]{};
    };
    struct Halfbands { // up 4x and down again
        Allpasses<stage1_coefs> up1;
        Allpasses<stage2_coefs> up2;
        Allpasses<stage2_coefs> down2;
        Allpasses<stage1_coefs> down1;
    };
    struct State {
        Allpasses<stage1_coefs> up1;
        Allpasses<stage2_coefs> up2;
        Allpasses<stage2_coefs> down2;
        Allpasses<stage1_coefs> down1;
        Halfbands dry;          // the phase-matched dry (issue #63)
        bool dry_warm = false;  // `dry` ran on the previous block
        float tone_s[2] = {0.0f, 0.0f}; // the Tone low-pass
        float ref_s[2] = {0.0f, 0.0f};  // the same on the input (Auto Gain's reference)
        double p_in = 0.0;               // Auto Gain's followers
        double p_out = 0.0;
        float auto_gain = 1.0f;
        // Smoothed settings (where the ramps are).
        float drive_gain = 1.0f;
        float out_gain = 1.0f;
        float tone_g = 0.0f;
        float tone_open = 0.0f;
        float auto_amount = 1.0f;
        int type = soft;
        int prev_type = soft; // the shaper a Type change fades from
        std::uint32_t fade_left = 0;
        bool primed = false; // false after reset: the ramps jump to their targets
    };

    double rate_ = 48000.0;
    float c1_[stage1_coefs]{};
    float c2_[stage2_coefs]{};
    float follow_a_ = 0.0f;          // the followers' coefficient per frame
    std::uint32_t fade_frames_ = 960; // oversampled frames of a Type fade
    std::uint32_t tail_frames_ = 240;

    // Targets (set_params).
    float drive_target_ = 1.0f;
    float out_target_ = 1.0f;
    float tone_target_ = 0.0f;
    float open_target_ = 0.0f;
    float auto_target_ = 1.0f;
    int type_target_ = soft;

    State state_;

    template <bool Dry>
    void run(float* left, float* right, float* dry_left, float* dry_right, std::uint32_t frames) noexcept;
    [[nodiscard]] float through_halfbands(float x, int ch, Halfbands& h) const noexcept;
};

// BITCRUSHER (issue #45, ADR 0060): fewer bits, and a lower sample rate by
// sample and hold, with no anti-alias filter (on purpose: the aliasing is
// the sound).
// Parameters (EffectParams indices; the slot's Mix is the chain's):
//   0 bits        1..16, whole bits (default 8)
//   1 downsample  the hold factor, 1..64 (default 4): a new input sample is
//                 taken every `downsample` frames (rate / downsample Hz) and
//                 held in between; 1 takes every frame. Fractional factors
//                 alternate hold lengths so the mean rate is exact (2.5: 3, 2,
//                 3, 2 ...)
//   2 dither      1 on, 0 off (default): TPDF dither of +-1 step, added to the
//                 held sample before it is quantized
//   3..7          unused
// Out-of-range values are clamped (bits rounded); NaN keeps the default.
//
// Quantization: mid-tread, as N-bit PCM: out = round(x / step) * step, step =
// 2^(1 - bits) (16 bits: 1/32768, 8 bits: 1/128, 1 bit: 1, so 1 bit gives -1,
// 0 and +1). No ceiling: the float bus keeps its headroom above 1. A held
// sample of exactly 0 stays 0, dither or not (digital silence stays silent).
// 16 bits with downsample 1 and no dither is within half a 16-bit step of the
// input (near pass-through, -96 dBFS).
//
// The hold: a frame counter since the last sample taken; when it reaches the
// factor the input is taken again and the counter drops by the factor. So
// samples are taken at frames ceil(k * factor) from the first (exactly every
// N frames for a whole factor N).
//
// No clicks: a bits change crossfades the old and the new quantization of
// the held sample over 5 ms (a change made during a fade waits for it to
// end); the downsample factor and the dither amount ramp linearly over each
// block. A changed factor only moves when the next sample is taken, so it
// adds no step of its own.
class BitcrusherEffect final : public Effect {
public:
    static constexpr std::size_t bits = 0;
    static constexpr std::size_t downsample = 1;
    static constexpr std::size_t dither = 2;

    static constexpr int min_bits = 1;
    static constexpr int max_bits = 16;
    static constexpr float min_downsample = 1.0f;
    static constexpr float max_downsample = 64.0f;
    static constexpr double bits_fade_seconds = 0.005; // a bits change's crossfade

    // The quantization step of `bit_count` bits: 2^(1 - bit_count).
    [[nodiscard]] static float step(int bit_count) noexcept;
    // `x` (plus `dither_steps` steps of dither) quantized to `bit_count` bits;
    // 0 stays 0.
    [[nodiscard]] static float quantize(float x, int bit_count, float dither_steps = 0.0f) noexcept;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override;
    void set_params(const EffectParams& params) noexcept override;
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    // The held sample may sound for up to ceil(factor) - 1 frames after the
    // input falls silent.
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override;
    void copy_state_from(const Effect& other) noexcept override;

    // Tests: the bits in use (the target of a running fade).
    [[nodiscard]] int bits_in_use() const noexcept { return state_.bits; }

private:
    struct State {
        float held[2] = {0.0f, 0.0f};  // the input sample being held
        float noise[2] = {0.0f, 0.0f}; // its dither, in steps (amount applied)
        float q[2] = {0.0f, 0.0f};     // held + noise quantized to `bits`
        float q_old[2] = {0.0f, 0.0f}; // ... to `old_bits` (a bits fade)
        double since = 0.0;            // frames since the last sample taken
        bool take_next = true;         // take the next frame (after reset)
        int bits = 8;
        int old_bits = 8;
        std::uint32_t fade_left = 0;   // frames left of a bits fade
        float factor = 4.0f;           // smoothed settings (where the ramps are)
        float dither = 0.0f;
        std::uint32_t rng = 0x9E3779B9u;
        bool primed = false;           // false after reset: the ramps jump to their targets
    };

    std::uint32_t fade_frames_ = 240;

    // Targets (set_params).
    int bits_target_ = 8;
    float factor_target_ = 4.0f;
    float dither_target_ = 0.0f;

    State state_;

    void take(float l, float r, float dither_amount) noexcept;
};

// FILTER (issue #46, ADR 0060): a multi-mode filter on the track.
// Parameters (EffectParams indices; the slot's Mix is the chain's):
//   0 mode    0 LP (default), 1 HP, 2 BP, 3 NOTCH
//   1 cutoff  Hz, 20..20000 (and below 0.49 x the sample rate; default 1000)
//   2 reso    0..1 (default 0): Q from the slope's Butterworth value to 25,
//             exponential, as the voice filter's (ADR 0057)
//   3 slope   0 12 dB / octave (default), 1 24 dB / octave
//   4..7      unused
// Out-of-range values are clamped (indices rounded); NaN keeps the default.
//
// Topology: two cascaded 2-pole TPT state-variable filters (the voice
// filter's, ADR 0057: stable while the coefficients move every frame), each
// out = wl LP + wb k BP + wh HP. Weights (1, 0, 0) LP, (0, 0, 1) HP,
// (0, 1, 0) BP (0 dB at the centre), (1, 0, 1) NOTCH, (1, 1, 1) the input.
//   12 dB: stage 1 is the filter, k = sqrt2 (1 / (25 sqrt2))^reso (Q 0.707
//          to 25); stage 2 is the input (weights 1, 1, 1; not run once
//          settled).
//   24 dB: LP / HP: a 4-pole Butterworth at reso 0 (-3 dB at the cutoff):
//          stage 1 Q 0.541, stage 2 Q 1.307 rising to 25 with reso.
//          BP / NOTCH: both stages the 12 dB stage (same k).
// A slope change glides stage 2's weights between the input and the mode.
//
// No zipper: the cutoff (in octaves), log k and every weight glide to the
// settings through two one-poles of 2.5 ms in series (5 ms in all; the
// second softens the start of a move), stepped once per chunk of 32 frames;
// g, k and the weights move linearly frame by frame in between (ADR 0057),
// so they never step. Chunks run on across blocks.
//
// The dry path (issue #63, ADR 0081): the filter shifts the phase, and
// against the plain dry a partial Mix cancels where the wet is near 180
// degrees (a resonant LP at Mix 0.5 notches out 1.4 x the cutoff). The
// matched dry is the input through first-order all-passes at the cutoff
// (same g), which have the LP / HP's phase at the cutoff and Butterworth
// Q's phase around it:
//   LP 12 dB: one all-pass;  HP 12 dB: one, inverted;
//   LP / HP 24 dB: two;      BP, NOTCH: the plain input (their phase is 0
//                            at the centre, where they pass).
// Its weights glide with the mode's.
class FilterEffect final : public Effect {
public:
    static constexpr std::size_t mode = 0;
    static constexpr std::size_t cutoff = 1;
    static constexpr std::size_t reso = 2;
    static constexpr std::size_t slope = 3;

    enum Mode : int { low_pass = 0, high_pass = 1, band_pass = 2, notch = 3 };
    static constexpr int mode_count = 4;
    enum Slope : int { db12 = 0, db24 = 1 };
    static constexpr int slope_count = 2;
    static constexpr float min_cutoff_hz = 20.0f;
    static constexpr float max_cutoff_hz = 20000.0f;
    static constexpr float default_cutoff_hz = 1000.0f;
    static constexpr double max_q = 25.0;
    static constexpr std::uint32_t chunk = 32;
    static constexpr double glide_seconds = 0.005;

    [[nodiscard]] static const char* mode_name(int mode_index) noexcept;
    // The stages' k (1 / Q) for a mode, slope and reso.
    [[nodiscard]] static double stage1_k(int mode_index, int slope_index, double reso_value) noexcept;
    [[nodiscard]] static double stage2_k(int mode_index, int slope_index, double reso_value) noexcept;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override;
    void set_params(const EffectParams& params) noexcept override;
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    [[nodiscard]] bool has_dry_path() const noexcept override { return true; }
    void process_with_dry(float* left, float* right, float* dry_left, float* dry_right,
                          std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override { return tail_frames_; }
    void copy_state_from(const Effect& other) noexcept override;

    // Tests: whether stage 2 ran on the last chunk (24 dB or gliding).
    [[nodiscard]] bool stage2_running() const noexcept { return state_.stage2; }

private:
    // The gliding settings and the per-frame coefficients share a layout:
    //   0 cutoff (log2 Hz; per frame: g), 1-2 log k (per frame: k) of
    //   stages 1-2, 3-5 stage 1's weights, 6-8 stage 2's, 9-11 the dry's
    //   (input, one all-pass, two all-passes).
    static constexpr int n_values = 12;
    using Values = std::array<double, n_values>;
    struct State {
        double s1[2][2]{}; // stage 1: [channel][ic1, ic2]
        double s2[2][2]{}; // stage 2
        double ap[2][2]{}; // the dry's all-passes: [channel][first, second]
        bool dry_warm = false; // the dry path ran on the previous block
        bool stage2 = false;   // stage 2 runs this chunk
        Values glide1{};       // the glide's first one-pole
        Values glide{};        // the settings, glided per chunk (the second)
        Values now{};          // the coefficients at the next frame
        Values step{};         // per frame, over this chunk
        Values end{};          // at this chunk's end
        std::uint32_t left = 0; // frames left in this chunk
        bool primed = false;    // false after reset: the glide jumps to the targets
    };

    double rate_ = 48000.0;
    double glide_a_ = 0.0; // each one-pole's coefficient per chunk
    // Settings (set_params) and what they glide to.
    int mode_ = low_pass;
    float cutoff_hz_ = default_cutoff_hz;
    float reso_ = 0.0f;
    int slope_ = db12;
    Values target_{};
    std::uint32_t tail_frames_ = 0;

    State state_;

    void update_targets() noexcept;
    void begin_chunk() noexcept;
    template <bool Dry>
    void run(float* left, float* right, float* dry_left, float* dry_right, std::uint32_t frames) noexcept;
};

// LO-FI (issue #192, ADR 0222): tape and vinyl wear in one slot.
// Parameters (EffectParams indices, all 0..1, default 0; the slot's Mix is
// the chain's):
//   0 age        adds its own amount of every part on top of the part's
//                setting (age_amount; clamped to 1)
//   1 wow        slow pitch drift, 0.5..1.5 Hz, up to +-25 cents
//   2 flutter    fast pitch drift, 6..12 Hz, up to +-8 cents
//   3 drive      tape saturation, 0..+24 dB into a soft curve, level-matched
//   4 hiss       filtered noise, up to -30 dBFS RMS per side (hiss^2)
//   5 crackle    clicks and pops, density and level rising together
//   6 low_pass   20 kHz (0) .. 1 kHz (1), log (low_pass_hz)
//   7 high_pass  20 Hz (0) .. 1 kHz (1), log (high_pass_hz)
// Out-of-range values are clamped; NaN reads as 0.
//
// The order: drive, then wow and flutter (a modulated delay), then hiss and
// crackle are added, then the band filters. The ADR adds the noise after
// the band filters and band-limits it too; the filters are linear, so
// filtering the sum is the same and costs one pair of filters, not two.
//
// Latency: the delay is always there, latency_frames() (ceil(2 ms): 96
// frames at 48 kHz), so turning WOW up never shifts the track. At the
// defaults the output is the input delayed by exactly that many frames
// (bit-exact). The dry path (Effect::has_dry_path) is the input through the
// same whole-frame delay, so a partial Mix doesn't comb.
//
// Wow and flutter: each is a drift in -1..1, smoothed noise (half-cosine
// glides to random targets of the other sign, each glide taking half a
// cycle at a random rate in the part's range), read from the delay line
// with an 8-tap Kaiser-windowed sinc (512 phases, linear between them;
// exact at whole frames). The depth in frames is chosen so the steepest
// glide gives the maximum pitch deviation; L and R take 0.88 of a shared
// drift plus and minus 0.12 of a second one. Their amounts slew at most
// 4 / s (wow) and 20 / s (flutter), so a fast move bends the pitch by
// at most about 10 cents (wow) and 2 cents (flutter) on top.
//
// Drive: x * g through the soft curve (DistortionEffect's SOFT), times an
// auto gain sqrt(P_in / P_out) of two 50 ms followers (stereo-linked,
// clamped to -36..+12 dB, held in silence), crossfaded in from the input
// over drive 0..0.1. So the level stays within about 1 dB of the input's.
//
// Hiss: white noise through a one-pole high-pass at 400 Hz and low-pass at
// 9 kHz, normalised to unit RMS, at hiss^2 x -30 dBFS, its own on each side.
// Crackle: clicks (a decaying impulse, 0.08 ms) at 4 + 196 c^2 per second
// and pops (a softer 0.6 ms thump) at 0.3 + 2 c per second, Poisson-timed,
// with random sign, size and balance; peak level up to (0.02 + 0.2 c)
// for a click, about (0.06 + 0.24 c) for a pop.
// Band: a 12 dB / octave state-variable low-pass and high-pass (Butterworth
// Q); over the first 5% of each knob the filter fades in from the plain
// signal (smoothstep), so 0 is no filter at all.
//
// Seeding: noise, crackle and the drifts come from one seed (seed(): the
// chain gives each slot its own, from the track and the slot), restarted by
// reset(), so renders repeat exactly.
//
// Smoothing: the settings are read every 16 frames (one-pole, 10 ms;
// wow and flutter slew-limited as above) and ramp linearly in between.
// Tail: endless while hiss or crackle is on (tape hiss sounds on its own),
// else the delay plus 50 ms.
class LofiEffect final : public Effect {
public:
    static constexpr std::size_t age = 0;
    static constexpr std::size_t wow = 1;
    static constexpr std::size_t flutter = 2;
    static constexpr std::size_t drive = 3;
    static constexpr std::size_t hiss = 4;
    static constexpr std::size_t crackle = 5;
    static constexpr std::size_t low_pass = 6;
    static constexpr std::size_t high_pass = 7;

    static constexpr float wow_min_hz = 0.5f;
    static constexpr float wow_max_hz = 1.5f;
    static constexpr float wow_max_cents = 25.0f;
    static constexpr float flutter_min_hz = 6.0f;
    static constexpr float flutter_max_hz = 12.0f;
    static constexpr float flutter_max_cents = 8.0f;
    static constexpr float max_drive_db = 24.0f;
    static constexpr float hiss_db = -30.0f;
    static constexpr float low_pass_top_hz = 20000.0f;
    static constexpr float low_pass_bottom_hz = 1000.0f;
    static constexpr float high_pass_bottom_hz = 20.0f;
    static constexpr float high_pass_top_hz = 1000.0f;
    static constexpr float band_open_until = 0.05f; // the filters fade in over 0..0.05
    static constexpr double latency_seconds = 0.002;
    static constexpr std::uint32_t chunk = 16;
    static constexpr int taps = 8;
    static constexpr int phases = 512;

    // AGE's own share of a part (`index` 1..7) at `age_value`.
    [[nodiscard]] static float age_amount(std::size_t index, float age_value) noexcept;
    // A part's amount with AGE added, clamped to 0..1.
    [[nodiscard]] static float effective(std::size_t index, float part, float age_value) noexcept;
    [[nodiscard]] static float low_pass_hz(float value) noexcept;  // 20 kHz * 20^-value
    [[nodiscard]] static float high_pass_hz(float value) noexcept; // 20 Hz * 50^value
    // How far a band knob bypasses its filter: 1 at 0, falling smoothly to 0
    // at band_open_until.
    [[nodiscard]] static float band_open(float value) noexcept;
    // The delay's latency at `sample_rate`: ceil(2 ms) in frames.
    [[nodiscard]] static std::uint32_t latency_frames(double sample_rate) noexcept;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override;
    void set_params(const EffectParams& params) noexcept override;
    void seed(std::uint64_t value) noexcept override;
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    [[nodiscard]] bool has_dry_path() const noexcept override { return true; }
    void process_with_dry(float* left, float* right, float* dry_left, float* dry_right,
                          std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override;
    void copy_state_from(const Effect& other) noexcept override;

    // Tests: the latency in use, the seed, the drive's auto gain.
    [[nodiscard]] std::uint32_t latency() const noexcept { return latency_; }
    [[nodiscard]] std::uint64_t seed_value() const noexcept { return seed_; }
    [[nodiscard]] float auto_gain_value() const noexcept { return state_.auto_gain; }

private:
    // A drift: half-cosine glides between random targets.
    struct Drift {
        float from = 0.0f;
        float to = 0.0f;
        float t = 1.0f;  // 0..1 through the glide
        float dt = 0.0f; // per chunk
    };
    struct Settings { // the smoothed values (what the targets glide to)
        float wow = 0.0f;
        float flutter = 0.0f;
        float drive = 0.0f;
        float hiss = 0.0f;    // linear gain
        float lp = 0.0f;      // the knobs, 0..1
        float hp = 0.0f;
    };
    struct State {
        std::uint32_t write = 0; // the delay line's write index
        Drift wow[2];
        Drift flutter[2];
        Settings now{};
        // At the chunk's start and per frame over it.
        float delay[2] = {0.0f, 0.0f};
        float drive_amount = 0.0f;
        float drive_gain = 1.0f;
        float auto_gain = 1.0f;
        float hiss = 0.0f;
        float lp_g = 0.0f;
        float hp_g = 0.0f;
        float lp_open = 1.0f;
        float hp_open = 1.0f;
        float p_in = 0.0f; // the drive's followers
        float p_out = 0.0f;
        float hiss_hp[2] = {0.0f, 0.0f}; // the hiss's one-poles
        float hiss_x[2] = {0.0f, 0.0f};
        float hiss_lp[2] = {0.0f, 0.0f};
        float click[2] = {0.0f, 0.0f};
        float pop[2] = {0.0f, 0.0f};
        float pop_lp[2] = {0.0f, 0.0f};
        float next_click = -1.0f; // frames to the next click / pop (< 0: to be drawn)
        float next_pop = -1.0f;
        bool crackle_live = false; // clicks or pops still sounding
        float lp_s[2][2]{}; // the band SVFs: [channel][ic1, ic2]
        float hp_s[2][2]{};
        bool band_lp = false; // the filters ran on the last chunk
        bool band_hp = false;
        std::uint64_t rng[3] = {1, 1, 1}; // noise, drifts, crackle
        bool primed = false; // false after reset: the settings jump to their targets
        bool dry_warm = false;
    };
    static constexpr int noise_stream = 0;
    static constexpr int drift_stream = 1;
    static constexpr int crackle_stream = 2;

    double rate_ = 48000.0;
    std::uint32_t latency_ = 96;
    std::uint32_t ring_ = 256;  // the delay line's length (a power of two)
    float max_delay_ = 200.0f;  // frames
    float wow_depth_ = 0.0f;     // frames at drift 1, wow 1
    float flutter_depth_ = 0.0f;
    float wow_slew_ = 0.0f;      // the amounts' slew per chunk
    float flutter_slew_ = 0.0f;
    float smooth_a_ = 0.0f;      // the one-pole per chunk
    float follow_a_ = 0.0f;      // the drive's followers, per frame
    float hiss_hp_a_ = 0.0f;
    float hiss_lp_a_ = 0.0f;
    float hiss_norm_ = 1.0f;
    float click_decay_ = 0.0f;
    float pop_decay_ = 0.0f;
    float pop_lp_a_ = 0.0f;
    std::uint32_t tail_frames_ = 0;
    std::uint64_t seed_ = 0x5EEDu;
    const float* kernel_ = nullptr; // (phases + 1) x taps, shared

    // Targets (set_params), with AGE added.
    Settings target_{};
    float crackle_ = 0.0f;

    std::vector<float> line_[2];     // the delay line, written twice (2 x ring_)
    std::vector<float> dry_line_[2]; // the dry's whole-frame delay (ring_)
    State state_;

    void reseed() noexcept;
    void next_drift(Drift& d, float min_hz, float max_hz) noexcept;
    [[nodiscard]] float uniform(int stream) noexcept; // 0..1
    template <bool Dry>
    void run(float* left, float* right, float* dry_left, float* dry_right, std::uint32_t frames) noexcept;
};

// AUTOPAN (issue #214, ADR 0244): the sound moves from side to side with an
// LFO, its stereo image rotated.
// Parameters (EffectParams indices; the slot's Mix is the chain's):
//   0 rate_mode        0 synced (default), 1 FREE, 2 MOD (below)
//   1 division         0..7: 4 BARS, 2 BARS, 1 BAR, 1/2 (default), 1/4, 1/8,
//                      1/16, 1/32 (a grid beat is a quarter note, a bar 4 beats)
//   2 feel             0 straight (default), 1 triplet (x 2/3), 2 dotted (x 3/2)
//   3 free_hz          FREE rate, 0.05..20.00 Hz (default 0.5; log)
//   4 depth            0..1 (default 0.5): 1 swings hard left to hard right;
//                      0 is bit-exact pass-through
//   5 shape            0 SINE (default), 1 TRIANGLE, 2 SQUARE, 3 SAW UP,
//                      4 SAW DOWN, 5 RANDOM
//   6 phase            0..360 degrees added to the cycle's position (default 0)
//   7 on_scene_launch  1 restart() restarts the cycle (default), 0 ignores it
// Out-of-range values are clamped (indices rounded); NaN keeps the default.
//
// Time as TREMOLO's (ADR 0079): synced, the cycle position is (grid beat -
// anchor) / cycle beats, locked to the bar also while stopped; the anchor
// is the grid's origin until restart() moves it to the block it is called
// in (reset() puts it back). FREE runs on its own; restart() sets it to 0.
//
// The position p = depth * shape(cycle position + phase), -1 (left) .. +1
// (right). At position 0 SINE and TRIANGLE are at the centre heading right,
// SQUARE is right, SAW UP left and SAW DOWN right. RANDOM: cycle n glides
// from target(n - 1) to target(n) along a raised cosine over the whole
// cycle, the targets uniform in -1..1 from a hash of the seed (seed(): the
// chain's, from the track and the slot) and n, counted from the anchor (FREE:
// from its start), so a restart or reset() starts the sequence again and
// renders repeat exactly. p moves at most a full swing (-1 to +1) per 2 ms
// (a slew limit): SQUARE, the SAWs, RANDOM's start, rate changes and
// restarts don't click. Depth ramps linearly over each block.
//
// MOD (issue #302, ADR 0348): p = depth * (2v - 1), v the rate source's
// output (0 left, 0.5 the centre, 1 right); no source is the centre. The
// rest as TREMOLO's MOD.
//
// Rotating the image (pan_matrix()): the image's half-width is w = 1 - |p|;
// the left input sits at p - w and the right at p + w, each with the
// equal-power law, summed. With q = |p| that is: the near side's input stays
// where it is, the far side's input moves by q, cos(q pi/2) of it staying
// and sin(q pi/2) going to the near side. A gain 1 / sqrt(1 + sin(q pi/2))
// on both outputs keeps a mono source's power exactly (+3 dB of coherent sum
// at |p| = 1 taken back); an uncorrelated wide source is 3 dB down at the
// extremes, as it narrows to one side. No latency, no tail.
class AutopanEffect final : public Effect {
public:
    static constexpr std::size_t rate_mode = 0;
    static constexpr std::size_t division = 1;
    static constexpr std::size_t feel = 2;
    static constexpr std::size_t free_hz = 3;
    static constexpr std::size_t depth = 4;
    static constexpr std::size_t shape = 5;
    static constexpr std::size_t phase = 6;
    static constexpr std::size_t on_scene_launch = 7;

    static constexpr int rate_mod = 2; // rate_mode's MOD
    static constexpr int rate_mode_count = 3;
    static constexpr int division_count = 8;
    static constexpr int default_division = 3; // 1/2
    static constexpr int feel_count = 3;
    enum Shape : int { sine = 0, triangle = 1, square = 2, saw_up = 3, saw_down = 4, random = 5 };
    static constexpr int shape_count = 6;
    static constexpr float min_hz = 0.05f;
    static constexpr float max_hz = 20.0f;
    static constexpr float default_hz = 0.5f;
    static constexpr float max_phase_degrees = 360.0f;
    static constexpr double edge_seconds = 0.002; // the slew limit: a full swing (2) per 2 ms

    // One cycle, in grid beats (quarter notes), of a division and feel; the
    // BARS divisions are bars of `beats_per_bar` beats (ADR 0323).
    [[nodiscard]] static double cycle_beats(int division_index, int feel_index,
                                            std::uint32_t beats_per_bar = 4) noexcept;
    // A division and feel as text ("4 BARS", "1 BAR T", "1/8D").
    [[nodiscard]] static const char* division_name(int division_index, int feel_index) noexcept;
    // A periodic shape's value at cycle position `at` (wrapped), -1..1
    // (unsoftened); RANDOM is random_position().
    [[nodiscard]] static float shape_value(int shape_index, double at) noexcept;
    // RANDOM's target for cycle `n` under `seed`: uniform in -1..1.
    [[nodiscard]] static float random_target(std::uint64_t seed, std::int64_t n) noexcept;
    // RANDOM at cycle position `at` (unwrapped: its floor is the cycle).
    [[nodiscard]] static float random_position(std::uint64_t seed, double at) noexcept;
    // The gains of position `p` (-1..1): out_left = m[0] * left + m[1] * right,
    // out_right = m[2] * left + m[3] * right. p = 0 is {1, 0, 0, 1} exactly.
    [[nodiscard]] static std::array<float, 4> pan_matrix(float p) noexcept;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override;
    void set_params(const EffectParams& params) noexcept override;
    void set_time(const EffectTime& time) noexcept override { time_ = time; }
    void restart() noexcept override;
    void seed(std::uint64_t value) noexcept override { seed_ = value; }
    void set_rate_source(const float* outputs) noexcept override { source_ = outputs; }
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override { return 0; }
    void copy_state_from(const Effect& other) noexcept override;

    // Tests: where the cycle is anchored (synced), the FREE cycle position
    // (unwrapped: cycles since its start), the position after the last
    // frame, the seed.
    [[nodiscard]] double anchor_beat() const noexcept { return anchor_beat_; }
    [[nodiscard]] double free_position() const noexcept { return free_pos_; }
    [[nodiscard]] float position() const noexcept { return pos_; }
    [[nodiscard]] std::uint64_t seed_value() const noexcept { return seed_; }

private:
    void follow(const float* source, float* left, float* right, std::uint32_t frames) noexcept; // MOD's process()

    double rate_ = 48000.0;
    float max_step_ = 2.0f / 96.0f; // the slew limit per frame
    const float* source_ = nullptr; // MOD: the next process() call's (issue #302)

    // Parameters (set_params).
    bool free_ = false;
    bool mod_ = false;
    int division_ = default_division;
    int feel_ = 0;
    double hz_ = 0.5;
    float depth_target_ = 0.5f;
    int shape_ = sine;
    double phase_ = 0.0; // in cycles, 0..1
    bool retrigger_ = true;
    EffectTime time_{};
    std::uint64_t seed_ = 0x5EEDu;

    // State.
    float depth_ = 0.0f;       // where the depth ramp is
    double anchor_beat_ = 0.0; // synced: the grid beat of cycle position 0
    double free_pos_ = 0.0;    // FREE: the cycle position at the next frame (unwrapped)
    float pos_ = 0.0f;         // the slewed position
    bool primed_ = false;      // pos_ follows the shape (false after reset: jump to it)
    RateFollower follower_;    // MOD
    // RANDOM: the cycle whose glide is cached, and its ends.
    std::int64_t random_cycle_ = 0;
    float random_from_ = 0.0f;
    float random_to_ = 0.0f;
    bool random_valid_ = false;
};

// EQ (issue #227, ADR 0250): a channel-strip EQ, in the order low cut, low
// shelf, mid bell, high shelf.
// Parameters (EffectParams indices; the slot's Mix is the chain's, default 1):
//   0 low_cut    Hz, 20 (OFF, default) .. 1000, log: a 24 dB / octave
//                Butterworth high-pass (-3 dB at the frequency)
//   1 low_gain   dB, -18..+18 (default 0): the low shelf
//   2 low_freq   Hz, 30..500, log (default 100): the shelf's midpoint
//   3 mid_gain   dB, -18..+18 (default 0): the bell
//   4 mid_freq   Hz, 100..10000, log (default 1000): the bell's centre
//   5 mid_q      0.3..10, log (default 0.7)
//   6 high_gain  dB, -18..+18 (default 0): the high shelf
//   7 high_freq  Hz, 1000..18000, log (default 8000): the shelf's midpoint
// Out-of-range values are clamped; NaN keeps the default. Frequencies above
// 0.49 x the sample rate are held there.
//
// Topology: 2-pole TPT state-variable filters (Simper / Zavalishin, as
// FILTER's: stable while the coefficients move every frame), each
// out = m0 in + m1 band + m2 low, with g = tan(pi f / rate), k = 1 / Q and
// A = 10^(gain / 40) (the RBJ cookbook's curves, exactly):
//   low cut:    two stages, k 2 cos(pi/8) and 2 cos(3 pi/8) (a 4-pole
//               Butterworth), each the high-pass (1, -k, -1), crossfaded
//               in from the input by a weight w: (1, -w k, -w);
//   low shelf:  g / sqrt(A), k sqrt2, (1, k (A - 1), A^2 - 1);
//   bell:       g, k 1 / (Q A), (1, k (A^2 - 1), 0);
//   high shelf: g sqrt(A), k sqrt2, (A^2, k (1 - A) A, 1 - A^2).
// response_db() is the same filters' magnitude, evaluated exactly (the TPT
// filter is the bilinear transform of the analog one, prewarped at g).
//
// No zipper: the settings (frequencies in octaves, gains in dB, ln Q, the
// low cut's on / off as w 0..1) glide through two one-poles of 5 ms in
// series (10 ms in all), stepped once per chunk of 16 frames; g, k and the
// m's move linearly frame by frame in between, so they never step. Chunks
// run on across blocks; settled, a chunk costs no coefficient maths.
//
// Neutral: a band whose gain is 0 dB (and has glided there), and the low
// cut at OFF (its w glided to 0), is not run and its state is cleared; a band
// coming back starts from silence at 0 dB (the identity), so it fades in with
// its gain. At the defaults process() leaves the buffer alone (bit-exact).
// No latency. The tail is the filters' own ring: the slowest running stage's
// decay to -120 dB (0 with nothing running).
//
// The dry path: none. A Mix below 1 blends the plain input (the curve is
// then the blend, response_db's `mix`); near the low cut's frequency, where
// its phase is turned furthest, a partial Mix dips.
class EqEffect final : public Effect {
public:
    static constexpr std::size_t low_cut = 0;
    static constexpr std::size_t low_gain = 1;
    static constexpr std::size_t low_freq = 2;
    static constexpr std::size_t mid_gain = 3;
    static constexpr std::size_t mid_freq = 4;
    static constexpr std::size_t mid_q = 5;
    static constexpr std::size_t high_gain = 6;
    static constexpr std::size_t high_freq = 7;

    static constexpr float cut_off_hz = 20.0f; // the low cut's bottom: OFF
    static constexpr float max_cut_hz = 1000.0f;
    static constexpr float max_gain_db = 18.0f;
    static constexpr float min_low_hz = 30.0f;
    static constexpr float max_low_hz = 500.0f;
    static constexpr float default_low_hz = 100.0f;
    static constexpr float min_mid_hz = 100.0f;
    static constexpr float max_mid_hz = 10000.0f;
    static constexpr float default_mid_hz = 1000.0f;
    static constexpr float min_q = 0.3f;
    static constexpr float max_q = 10.0f;
    static constexpr float default_q = 0.7f;
    static constexpr float min_high_hz = 1000.0f;
    static constexpr float max_high_hz = 18000.0f;
    static constexpr float default_high_hz = 8000.0f;
    static constexpr std::uint32_t chunk = 16;
    static constexpr double glide_seconds = 0.01;

    // The bands, for band_running(): the low cut, the shelves, the bell.
    enum Band : int { cut_band = 0, low_band = 1, mid_band = 2, high_band = 3 };
    static constexpr int band_count = 4;

    // Whether a low_cut value is ON (above the OFF at 20 Hz).
    [[nodiscard]] static bool cut_on(float value) noexcept { return value > cut_off_hz; }
    // The response (magnitude in dB) of `params`, settled, at `hz` at
    // `sample_rate`, with the slot's `mix` (0 dry .. 1 wet) blending the input
    // back as the chain does. Any thread: the app's curve (ADR 0250).
    [[nodiscard]] static double response_db(const EffectParams& params, double hz, double sample_rate,
                                            float mix = 1.0f) noexcept;

    EqEffect() noexcept;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override;
    void set_params(const EffectParams& params) noexcept override;
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override { return state_.tail_frames; }
    void copy_state_from(const Effect& other) noexcept override;

    // Tests: whether `band` ran on the last chunk; whether nothing runs and
    // nothing glides (process() returns at once).
    [[nodiscard]] bool band_running(int band) const noexcept;
    [[nodiscard]] bool idle() const noexcept;

private:
    // The settings, as they glide: 0 low cut (log2 Hz), 1 its w (0 OFF, 1
    // ON), 2 low gain (dB), 3 low freq (log2 Hz), 4 mid gain, 5 mid freq,
    // 6 mid Q (ln), 7 high gain, 8 high freq.
    static constexpr int n_settings = 9;
    using Settings = std::array<double, n_settings>;
    // One stage's coefficients: g, k and out = m0 in + m1 band + m2 low.
    struct Coefs {
        double g = 0.0;
        double k = 1.0;
        double m0 = 1.0;
        double m1 = 0.0;
        double m2 = 0.0;
    };
    // The stages, in order: the low cut's two, the low shelf, the bell, the
    // high shelf.
    static constexpr int stage_count = 5;
    struct Stage {
        double ic[2][2]{}; // [channel][ic1, ic2]
        Coefs now{};       // at the next frame (moving) or for the chunk (not)
        Coefs step{};      // per frame, over this chunk
        Coefs end{};       // at this chunk's end
        double c1 = 1.0;   // 1 / (1 + g (g + k)), g c1, g^2 c1 (not moving)
        double c2 = 0.0;
        double c3 = 0.0;
        bool active = false; // runs this chunk
        bool moving = false; // its coefficients move over this chunk
    };
    struct State {
        std::array<Stage, stage_count> stages{};
        Settings glide1{};      // the glide's first one-pole
        Settings glide{};       // the settings, glided per chunk (the second)
        std::uint32_t left = 0; // frames left in this chunk
        std::uint32_t tail_frames = 0;
        bool primed = false; // false after reset: the glide jumps to the targets
        bool idle = false;   // nothing ran this chunk and the glide had settled
    };

    double rate_ = 48000.0;
    double glide_a_ = 0.0; // each one-pole's coefficient per chunk
    Settings target_{};

    State state_;

    [[nodiscard]] static Settings settings_of(const EffectParams& params) noexcept;
    [[nodiscard]] static bool stage_on(int stage, const Settings& s) noexcept;
    [[nodiscard]] static Coefs stage_coefs(int stage, const Settings& s, double rate) noexcept;
    void begin_chunk() noexcept;
    static void run_stage(Stage& st, float* left, float* right, std::uint32_t frames) noexcept;
};

class ReverbNetwork;

// REVERB (issue #218, ADR 0245): the return reverb's sound (ADR 0091,
// reverb_network.hpp: a 16-line feedback delay network) in a slot.
// Parameters (EffectParams indices, the same as ReverbParam's; the slot's
// Mix is the dry / wet, 25% when added: default_effect_mix):
//   0 size          0..1 (default 0.5): line lengths 0.2x .. 1x of 40 .. 100 ms
//   1 decay         RT60, 0.2..20 s (default 2)
//   2 pre_delay     0..200 ms (default 10)
//   3 damp          0..1 (default 0.4): RT60 at Nyquist = Decay x (1 - 0.95 Damp)
//   4 width         0..1 (default 1): 0 mono
//   5 freeze        0 off (default), 1 on: the tail holds, the input is muted
//   6 tail_on_stop  1 on (default), 0 off: the tail is cleared when the
//                   transport stops (over 10 ms)
//   7               unused
// Out-of-range values are clamped (switches rounded); NaN keeps the value.
//
// The network is the return's, its output 100% wet; the chain's Mix blends
// it with the dry. Its lines and pre-delay are allocated in prepare() (the
// control thread, when the effect is made), for the rate in use: a power of
// two above 100 ms per line and 200 ms of pre-delay per side (at 48 kHz
// 16 x 8208 + 2 x 16384 floats, 656 KB; an empty slot holds none). No
// latency, no dry path (the dry is the plain input).
//
// The tail: while the network holds sound tail_frames() is endless_tail (the
// chain runs it on a silent bus); once it has gone idle (input, writes and
// output under -120 dBFS for longer than the longest line plus Pre) it is 0,
// so the chain may rest. Frozen, it never goes idle. Tail on Stop off: a
// fall of EffectTime::playing (set_time) clears it, as the return's. PANIC
// HOLD resets the chain's effects: reset() forgets the tail at once (O(1)).
class ReverbEffect final : public Effect {
public:
    static constexpr std::size_t size = 0;
    static constexpr std::size_t decay = 1;
    static constexpr std::size_t pre_delay = 2;
    static constexpr std::size_t damp = 3;
    static constexpr std::size_t width = 4;
    static constexpr std::size_t freeze = 5;
    static constexpr std::size_t tail_on_stop = 6;
    static constexpr std::size_t param_count = 7;
    static constexpr float default_mix = 0.25f;

    ReverbEffect(); // off the audio thread (the network, without buffers)
    ~ReverbEffect() override;
    ReverbEffect(const ReverbEffect&) = delete;
    ReverbEffect& operator=(const ReverbEffect&) = delete;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override;
    void set_params(const EffectParams& params) noexcept override;
    void set_time(const EffectTime& time) noexcept override;
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override;
    void copy_state_from(const Effect& other) noexcept override;

    // Tests: the network (its lines, idle, buffers).
    [[nodiscard]] const ReverbNetwork& network() const noexcept { return *reverb_; }

private:
    std::unique_ptr<ReverbNetwork> reverb_;
    bool playing_ = false; // the transport at the last set_time
};

} // namespace pun::engine
