// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// MIDI FX (issue #54, ADR 0059): a chain of up to 4 MIDI effects per track,
// between the track's note input (live notes and clip notes alike) and its
// instrument. The played-notes buffer, + ADD LAST and REC keep the notes as
// played, before the chain (the engine records them before it routes them).
//
// The effect interface (MidiEffect) is event driven and sample accurate:
//   - note(): a note comes in at `time.now` (engine sample time); the effect
//     emits what is due now into a fixed-capacity output buffer
//     (MidiNoteOut, preallocated) and keeps anything for later (an arp step,
//     a strum) in its own scheduler state;
//   - next_due(): the sample time of the earliest event it holds for later;
//   - advance(): emits what has fallen due by `time.now`.
// The engine splits its render at every chain's next_due(), as it does at
// commands and clip notes, so a scheduled event sounds at its exact frame at
// any block size. MidiFxTime carries the grid (beat position, the beat's
// length in frames, frames to the next beat) for grid-synced effects.
//
// Structure (which effect is in which slot) is a snapshot, as in the TRACK
// FX chain (0078): every add, remove, replace, duplicate or move builds a
// new MidiFxChainSnapshot on the control side and publishes it through a
// SnapshotExchange. Each effect is a MidiFxUnit, made off the audio thread
// when its slot is filled. ON / OFF, the parameters and BYPASS are atomics;
// any change bumps a counter, and the audio thread looks at the chain again
// at the start of the next block (one relaxed load per track per block when
// nothing changed).
//
// The running chain is the ON effects in slot order, or none under BYPASS
// (or with no effect ON): then notes go straight to the instrument, exactly
// as with no chain. BYPASS pauses the effects instead of resetting them
// (issue #55): MidiEffect::pause() / resume(), so a latched arp picks up its
// notes again when BYPASS comes off.
//
// Note-off bookkeeping: the chain counts the notes held at every boundary
// (its input, between effects, its output). When the running chain changes
// (add, remove, replace, ON / OFF, move, BYPASS), from the first effect that
// differs on:
//   1. every note held at the old output gets its note off at the
//      instrument (so removing an effect ends the notes it holds);
//   2. the old effects from there on are reset() (pending events dropped),
//      and so are the new ones;
//   3. the notes held going into that point (keys still down, clip notes
//      still sounding, an earlier effect's output) are fed into the new
//      chain from there, so they sound through it.
// Every note the chain emits gets its note off, through every change, PANIC
// (panic(): everything dropped, the engine releases the voices) and
// prepare().

#include <pun/engine/mod_params.hpp>
#include <pun/engine/mutex.hpp>
#include <pun/engine/snapshot_exchange.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>

namespace pun::engine {

inline constexpr std::size_t midi_fx_slot_count = 4;
// The chorder uses 11 (issue #56; #289: its played order, 9 and 10, hidden).
// Only the first midi_fx_mod_params (9) are modulation targets.
inline constexpr std::size_t midi_fx_param_count = 11;
// Notes one effect may emit in one call (note() or advance()); more are dropped.
inline constexpr std::size_t midi_fx_out_capacity = 128;
inline constexpr std::int64_t midi_fx_never = std::numeric_limits<std::int64_t>::max();

// The effect types. The arpeggiator, chorder and offset come with their own
// issues; pass_through is the test effect.
enum class MidiFxType : std::uint8_t { none, pass_through, arp, chord, offset, glide };

[[nodiscard]] constexpr bool valid_midi_fx_type(MidiFxType t) noexcept
{
    return t == MidiFxType::pass_through || t == MidiFxType::arp || t == MidiFxType::chord ||
           t == MidiFxType::offset || t == MidiFxType::glide;
}

// "ARP", "CHORD", "OFFSET", "GLIDE", "TEST", or "" for none.
[[nodiscard]] const char* midi_fx_type_name(MidiFxType t) noexcept;

// A step an effect played (issue #55: the arpeggiator's step strip), for
// the UI. `playing` false: the effect stopped stepping (nothing lit).
struct MidiFxStep {
    std::uint16_t index = 0;  // the step's place in the effect's pattern (0-based)
    std::uint16_t count = 0;  // steps in the pattern
    std::uint8_t pitch = 0;   // the note it played
    std::uint8_t velocity = 0; // 1-127
    bool playing = false;
};

// The legato mark (ADR 0205): a note on from GLIDE with glide_from >= 0 is
// played legato from the note `glide_from` (a note the chain sent and has
// not ended yet): the instrument keeps that note's voice and slides its
// pitch, from wherever it is now, to `pitch` over `glide_frames` frames
// (0: at once). GLIDE sends the note off of `glide_from` right after.
// OFFSET passes the mark on, transposed, and sends marked notes of its own
// when it moves held notes (ADR 0358). GLIDE passes a mark from a key it
// holds on (the new pitch takes the old key's place), and ARP takes the
// new pitch in place of the old in its notes; the other effects make notes
// of their own, without it.
struct MidiNote {
    std::uint8_t pitch = 0;
    float velocity = 0.0f; // 0..1 (a note off's is 0)
    bool on = false;
    std::int16_t glide_from = -1; // -1: no mark
    std::uint32_t glide_frames = 0;
    // The ARP's step (issue #410, ADR 0433): nonzero on a note on an ARP
    // played as a step, a new number each step; the effects after it pass it
    // on (CHORD on every note of the step's chord, OFFSET and GLIDE on the
    // note they make of it). 0: not a step. A SPEECH track sings the next
    // syllable on each new step.
    std::uint32_t step = 0;

    [[nodiscard]] bool legato() const noexcept { return on && glide_from >= 0; }
};

// A parameter set; what each value means belongs to the type.
struct MidiFxParams {
    std::array<float, midi_fx_param_count> values{};
};

// Where the note or the advance falls (the clock at `now`).
struct MidiFxTime {
    std::int64_t now = 0;               // engine sample time
    double sample_rate = 48000.0;
    double grid_beat = 0.0;             // the bar grid's beat position at `now` (runs whether or not the transport plays)
    double beat_frames = 24000.0;       // the length of the beat in progress, in frames
    std::int64_t frames_to_next_beat = 0; // from `now` to the grid's next beat boundary (0: `now` is one)
    std::int64_t next_beat = 0;         // that boundary's index
    std::uint32_t beats_per_bar = 4;
    // Issue #437 (ADR 0459): the grid beat of the bar line where the current
    // meter started (GridState::meter_beat): bar lines fall on it +
    // k x beats_per_bar (the ARP's 1 BAR steps).
    std::int64_t meter_beat = 0;
    double tempo_bpm = 120.0;
    bool playing = false;               // the transport
    double song_beat = 0.0;             // the transport's beat position (while playing)
    // advance() only (issue #303): the modulators that are high (bit m: M(m+1)
    // on and at 50% or more, ModMatrix::high()) in the sub-block `now` is in.
    std::uint32_t mod_high = 0;
};

// A fixed-capacity output buffer (no allocation once made).
class MidiNoteOut {
public:
    // False (the note dropped, and counted) when full.
    bool push(const MidiNote& n) noexcept
    {
        if (size_ == notes_.size()) {
            ++dropped_;
            return false;
        }
        notes_[size_++] = n;
        return true;
    }
    void clear() noexcept
    {
        size_ = 0;
        step_count_ = 0;
        param_count_ = 0;
    }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] const MidiNote& operator[](std::size_t i) const noexcept { return notes_[i]; }
    [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }

    // Steps played in this call, for the UI (a few per call; more are dropped).
    static constexpr std::size_t step_capacity = 8;
    void push_step(const MidiFxStep& s) noexcept
    {
        if (step_count_ < steps_.size()) {
            steps_[step_count_++] = s;
        }
    }
    [[nodiscard]] std::size_t step_count() const noexcept { return step_count_; }
    [[nodiscard]] const MidiFxStep& step(std::size_t i) const noexcept { return steps_[i]; }

    // Parameters the effect writes back into its own slot (issue #56: the
    // chorder's captured CUSTOM chord); the chain stores them after the call.
    static constexpr std::size_t param_write_capacity = 8;
    struct ParamWrite {
        std::size_t index = 0;
        float value = 0.0f;
    };
    void push_param(std::size_t index, float value) noexcept
    {
        if (param_count_ < params_.size() && index < midi_fx_param_count) {
            params_[param_count_++] = ParamWrite{index, value};
        }
    }
    [[nodiscard]] std::size_t param_count() const noexcept { return param_count_; }
    [[nodiscard]] const ParamWrite& param(std::size_t i) const noexcept { return params_[i]; }

private:
    std::array<MidiNote, midi_fx_out_capacity> notes_{};
    std::size_t size_ = 0;
    std::uint64_t dropped_ = 0;
    std::array<MidiFxStep, step_capacity> steps_{};
    std::size_t step_count_ = 0;
    std::array<ParamWrite, param_write_capacity> params_{};
    std::size_t param_count_ = 0;
};

class MidiEffect {
public:
    virtual ~MidiEffect() = default;
    // Off the audio thread; may allocate.
    virtual void prepare(double /*sample_rate*/) {}
    // The rest: audio thread, no allocation, no locks.
    // Forget everything: held notes, pending events, latch. Emits nothing
    // (the chain ends the notes the effect sent).
    virtual void reset() noexcept = 0;
    // PANIC (ADR 0094): drop held notes, latch off. Emits nothing.
    virtual void panic() noexcept { reset(); }
    // At the start of a block where the settings may have changed.
    virtual void set_params(const MidiFxParams& /*params*/) noexcept {}
    // A note in at time.now; what is due now goes into `out`. An effect may
    // keep an event due now for the advance() at the same time.now (its
    // next_due() is then time.now), so that every note coming in on this
    // frame is in first (the arp's step, issue #153): the chain's owner
    // calls advance() after a frame's notes.
    virtual void note(const MidiNote& in, const MidiFxTime& time, MidiNoteOut& out) noexcept = 0;
    // Emits what has fallen due by time.now.
    virtual void advance(const MidiFxTime& /*time*/, MidiNoteOut& /*out*/) noexcept {}
    // The sample time of the earliest event held for later (midi_fx_never: none).
    [[nodiscard]] virtual std::int64_t next_due() const noexcept { return midi_fx_never; }
    // The beat in progress changed its length (issue #339: a scene launched at
    // once with a tempo): work out the next event again.
    virtual void retime() noexcept {}
    // Follows a modulator (issue #303, ADR 0348: the ARP's rate MOD), read
    // from MidiFxTime::mod_high in advance(). Fixed by set_params().
    [[nodiscard]] virtual bool follows_mod() const noexcept { return false; }
    // ... and has notes to play with it now: the chain's owner calls
    // advance() at every modulation sub-block's first frame, and after every
    // frame's notes, whatever next_due() says (a rise isn't known ahead).
    [[nodiscard]] virtual bool mod_wake() const noexcept { return false; }
    // BYPASS (issue #55, ADR 0059 "BYPASS pauses the latch"): the chain
    // calls pause() instead of reset() on the effects that leave the running
    // chain because BYPASS turned on, and resume() instead of reset() on
    // those that join it because BYPASS turned off. Both emit nothing (the
    // chain ends the notes the effect sent, and feeds the keys still held
    // after resume()). An effect may keep across the pause what it should
    // resume with (the arpeggiator: its latched notes); by default both are
    // reset(). resume() on an effect that was not paused is reset().
    virtual void pause() noexcept { reset(); }
    virtual void resume() noexcept { reset(); }
    // Transport STOP and STOP ALL (ADR 0205): a latch that holds notes no
    // key holds any more lets them go (their note offs into `out`). By
    // default nothing (the arp's LATCH plays on, ADR 0094).
    virtual void release_hold(const MidiFxTime& /*time*/, MidiNoteOut& /*out*/) noexcept {}
    // Stepping now (the chain tells the UI when a reset stops it).
    [[nodiscard]] virtual bool stepping() const noexcept { return false; }
};

// The arpeggiator (issue #55, ADR 0059). Takes the notes in and plays them
// one at a time, on the grid, as a pattern:
//   mode      0 UP, 1 DOWN, 2 UP-DN, 3 RANDOM, 4 AS PLAYED;
//   division  -2..3: 1 BAR, 1/2, 1/4, 1/8, 1/16 (default), 1/32 (a quarter
//             note is a grid beat; issue #437, ADR 0459: 1 BAR is the meter's
//             bar, its steps on the bar lines; 1 BAR and 1/2 below 0 so that a
//             build from before them, which clamps to 0..3, reads them as 1/4);
//   feel      0 straight (default), 1 triplet (x 2/3), 2 dotted (x 3/2);
//   octaves   1 (default) .. 4;
//   gate      0.01 .. 1 of the step (default 0.5); 1 is legato;
//   swing     0.5 (default, straight) .. 0.75: every second step is late;
//   latch     0 off (default), 1 on;
//   velocity  0 .. 1 (default 1): scales the velocity of every note it plays,
//             in SYNC and MOD, down to velocity 1 (issue #304, ADR 0348);
//   rate_mode 0 SYNC (default), 1 MOD (issue #303, ADR 0348; see below);
//   source    MOD's modulator, 0..15: M1 (default) .. M16.
// rate_mode and source are choices, past the modulation targets
// (midi_fx_mod_params). 8 is free. division is a modulation target over its
// six steps (rounded; a change lands at the next step, as any rate change).
// velocity is a modulation target, and a note takes its value at the note's
// own frame (MidiFxChain::set_arp_velocity), not the last sub-block's.
// Note order with notes n (sorted by pitch, or in the order they were
// played for AS PLAYED) over k octaves: U = n, n + 12, ... n + 12(k-1),
// notes above 127 left out (C E G, 2 oct: C E G C' E' G').
//   UP: U. DOWN: U reversed. AS PLAYED: U (played order).
//   UP-DN: U, then U reversed without its ends: C E G C' E' G' E' C' G E
//          (2N - 2 steps for N > 1; one note: just it).
//   RANDOM: each step one of U, uniform, from a seeded xorshift (seed()).
// Steps sit on the grid: step s at grid beat O + s x L (L the step's length
// in beats; O 0, or for 1 BAR the meter's bar line, MidiFxTime::meter_beat,
// modulo the bar), every odd step later by (2 swing - 1) x L. A meter change
// moves 1 BAR's steps onto the new bar lines from the next step on. A note sounds from its
// step's frame for gate x the step's length (to the next step at gate 1).
// It starts at the first step on or after the first key, from the
// pattern's start; notes joining or leaving keep the pattern's place. A
// step on a note's own frame plays in the advance() at that frame, after
// every note of the frame is in (issue #153: a chord from a CHORD before
// it, or a clip's chord, starts from its pattern's first note).
// Latch: see the ADR (keys after all were up replace, added keys join,
// LATCH off stops at the next step).
// MOD: the source's rhythm instead of the grid's. While there are notes to
// play, one sounds exactly while the source is high (MidiFxTime::mod_high):
// each rise plays the pattern's next note, the drop ends it. Keys pressed
// while it is high, with nothing playing, start at once. The last key up
// (no LATCH; or LATCH off with no key down) ends the note and the pattern at
// once; one key of several leaves the note until the drop. Division, feel,
// gate and swing do nothing. A change of rate_mode or source ends the note
// sounding; if the (new) source is high the next one starts.
class ArpMidiEffect final : public MidiEffect {
public:
    enum Param : std::size_t { mode = 0, division = 1, feel = 2, octaves = 3, gate = 4, swing = 5, latch = 6,
                             velocity = 7, rate_mode = 9, source = 10 };
    enum RateMode : int { rate_sync = 0, rate_mod = 1 };
    enum Mode : int { up = 0, down = 1, up_down = 2, random = 3, as_played = 4 };
    static constexpr int mode_count = 5;
    // Issue #437 (ADR 0459): division runs min_division (1 BAR) ..
    // max_division (1/32), division_count values, slow to fast.
    static constexpr int bar_division = -2;
    static constexpr int half_division = -1;
    static constexpr int min_division = bar_division;
    static constexpr int max_division = 3;
    static constexpr int default_division = 2; // 1/16
    static constexpr int division_count = max_division - min_division + 1;
    static constexpr int feel_count = 3;
    static constexpr int max_octaves = 4;
    static constexpr int source_count = 16; // the modulators (modulator_count)
    static constexpr float min_gate = 0.01f;
    static constexpr float min_swing = 0.5f;
    static constexpr float max_swing = 0.75f;
    static constexpr float min_note_velocity = 1.0f / 127.0f; // what `velocity` leaves of a note at least
    static constexpr std::size_t max_pattern = 128 * max_octaves * 2;
    static constexpr std::uint64_t default_seed = 0x9E3779B97F4A7C15ull;

    // A step's length in grid beats (quarter notes); 1 BAR's is
    // `beats_per_bar` (0: 4).
    [[nodiscard]] static double step_beats(int division_index, int feel_index,
                                           std::uint32_t beats_per_bar = 4) noexcept;
    // "1 BAR", "1 BAR T", "1/2D", "1/16", "1/16T", "1/16D".
    [[nodiscard]] static const char* division_name(int division_index, int feel_index) noexcept;
    // "UP", "DOWN", "UP-DN", "RANDOM", "AS PLAYED".
    [[nodiscard]] static const char* mode_name(int mode_index) noexcept;
    // "SYNC", "MOD".
    [[nodiscard]] static const char* rate_mode_name(int rate_mode_index) noexcept;
    [[nodiscard]] static MidiFxParams defaults() noexcept;

    ArpMidiEffect() noexcept { reset(); }
    void reset() noexcept override;
    void panic() noexcept override { reset(); }
    void pause() noexcept override;
    void resume() noexcept override;
    void set_params(const MidiFxParams& params) noexcept override;
    void note(const MidiNote& in, const MidiFxTime& time, MidiNoteOut& out) noexcept override;
    void advance(const MidiFxTime& time, MidiNoteOut& out) noexcept override;
    [[nodiscard]] std::int64_t next_due() const noexcept override { return next_due_; }
    void retime() noexcept override { next_due_ = 0; } // issue #339
    [[nodiscard]] bool stepping() const noexcept override { return running_; }
    [[nodiscard]] bool follows_mod() const noexcept override { return mod_; }
    [[nodiscard]] bool mod_wake() const noexcept override { return mod_ && set_count_ > 0; }

    // `velocity` until the next set_params() or set_velocity() (issue #304).
    void set_velocity(float scale) noexcept { velocity_ = scale; }

    // The RANDOM sequence's seed, from the next reset() on (and now).
    void seed(std::uint64_t s) noexcept
    {
        seed_ = s != 0 ? s : default_seed;
        rng_ = seed_;
    }
    // Tests and UI: the notes it plays (in pattern order) and their count.
    [[nodiscard]] std::size_t pattern_size() const noexcept { return seq_len_; }
    [[nodiscard]] std::uint8_t pattern(std::size_t i) const noexcept { return i < seq_len_ ? seq_[i] : 0; }
    [[nodiscard]] std::size_t notes_held() const noexcept { return set_count_; }
    [[nodiscard]] bool paused() const noexcept { return paused_; }

    // Where its steps fall (issue #424, ADR 0449: a SPEECH clip counts them
    // from its position). Step s at grid beat origin + s x step, odd steps
    // `swing` beats later; `last` the grid beat of the step played last.
    // `sync` false (rate MOD): the steps aren't on the grid.
    struct Grid {
        double step = 0.25;
        double swing = 0.0;
        double last = 0.0;
        bool latch = false;
        bool sync = true;
        double origin = 0.0; // issue #437: 1 BAR's steps on the meter's bar lines
    };
    [[nodiscard]] Grid grid() const noexcept
    {
        return Grid{step_len_, (2.0 * static_cast<double>(swing_) - 1.0) * step_len_, last_beat_, latch_, !mod_,
                    origin_};
    }

private:
    struct Entry {
        std::uint8_t pitch = 0;
        float velocity = 0.0f;
    };
    // The frame of step `s` if it can be placed exactly now, else unplaced (it
    // lies past the grid's next beat boundary: `wake` is where to look again).
    [[nodiscard]] std::int64_t step_frame(std::int64_t s, const MidiFxTime& time, std::int64_t& wake) const noexcept;
    [[nodiscard]] double step_beat(std::int64_t s) const noexcept;
    [[nodiscard]] std::int64_t first_step(const MidiFxTime& time) const noexcept;
    void play_step(std::int64_t frame, const MidiFxTime& time, MidiNoteOut& out) noexcept;
    void play_next(MidiNoteOut& out) noexcept;   // the pattern's next note (there is one)
    void drop_unheld() noexcept;                 // LATCH off: the notes no key holds go
    void stop(MidiNoteOut& out) noexcept;        // nothing left to play: the note ends, the pattern starts over
    void take_cut(MidiNoteOut& out) noexcept;
    void advance_mod(const MidiFxTime& time, MidiNoteOut& out) noexcept;
    void end_sounding(MidiNoteOut& out) noexcept;
    void add(std::uint8_t pitch, float note_velocity) noexcept;
    void remove(std::uint8_t pitch) noexcept;
    void build() noexcept;
    void update_next(const MidiFxTime& time) noexcept;
    void take_regrid(const MidiFxTime& time) noexcept;
    // Issue #437: the step's length and origin from the division, feel and
    // meter; a change while running finds the next step again.
    void update_length() noexcept;
    void follow_meter(const MidiFxTime& time) noexcept;

    // Parameters.
    int mode_ = up;
    int division_ = default_division;
    int feel_ = 0;
    int octaves_ = 1;
    float gate_ = 0.5f;
    float swing_ = 0.5f;
    bool latch_ = false;
    double step_len_ = 0.25; // beats
    double origin_ = 0.0;    // beats: step 0's (1 BAR: the bar line's place in the bar, else 0)
    std::uint32_t bar_beats_ = 4;   // the meter, as last seen
    std::int64_t meter_beat_ = 0;   // ... and its anchor
    float velocity_ = 1.0f;
    bool mod_ = false;       // rate MOD
    int source_ = 0;

    // Notes: the arp's set (played order) and the keys down.
    std::array<Entry, 128> set_{};
    std::size_t set_count_ = 0;
    std::array<bool, 128> in_set_{};
    std::array<std::uint8_t, 128> down_{}; // per key: note ons not yet off
    std::size_t down_count_ = 0;

    // The pattern.
    std::array<std::uint8_t, max_pattern> seq_{};
    std::array<float, max_pattern> seq_vel_{};
    std::size_t seq_len_ = 0;
    std::size_t up_len_ = 0; // U's length (RANDOM picks from it)

    // Stepping.
    bool running_ = false;
    bool regrid_ = false;     // find the next step again at the next advance
    bool cut_ = false;        // rate_mode or source changed: the note sounding ends at the next note() or advance()
    std::int64_t step_ = 0;   // the next step's index on the grid
    std::size_t pos_ = 0;     // the next step's place in the pattern
    int sounding_ = -1;       // the pitch sounding, -1: none
    std::int64_t off_due_ = midi_fx_never;
    std::int64_t next_due_ = midi_fx_never;
    bool paused_ = false;
    std::uint64_t seed_ = default_seed;
    std::uint64_t rng_ = default_seed;
    std::uint32_t step_number_ = 0; // the last step's MidiNote::step (kept through reset())
    double last_beat_ = 0.0;        // the last step's grid beat (issue #424)
};

// The chorder (issue #56, ADR 0059, as built in ADR 0097). Each key in
// plays a chord built on it:
//   shape      0 MAJ (0 4 7), 1 MIN (0 3 7), 2 7TH (0 4 7 10), 3 SUS4 (0 5 7),
//              4 POWER (0 7), 5 CUSTOM (the `custom` intervals);
//   inversion  0 (root position) .. : the lowest k notes up an octave
//              (k clamped to the chord's notes - 1);
//   voicing    0 CLOSE; 1 OPEN: the second-lowest note up an octave;
//              2 DROP-2: the second-highest note down an octave (both for
//              chords of 3 notes or more, after the inversion);
//   strum      ms between successive notes (0 .. 250; 0: together);
//   strum_sync 0: the strum in ms; 1..4: a 1/64, 1/32, 1/16 or 1/8 note
//              between successive notes (a quarter note is a grid beat);
//   strum_dir  0 UP (lowest first), 1 DOWN (highest first), 2 PLAYED (the
//              captured order, issue #289, ADR 0329 / 0331; see below);
//   vel_tilt   -1 .. 1: velocity x (1 + tilt x (x - 0.5)), x = 0 for the
//              lowest note .. 1 for the highest (positive: the top louder);
//   custom     the CUSTOM chord: bit i - 1 set = interval i (1 .. 24) above
//              the root, the root always in;
//   capture    1 arms the CUSTOM capture: the next chord played (from the
//              first key down until all keys are up) passes through as
//              played and becomes `custom`, its intervals from its lowest
//              note (above 24 left out); then shape is CUSTOM, order and
//              order_mask the order it was played in, strum_dir PLAYED and
//              capture 0 (written back to the slot);
//   order      hidden, set by a capture: the Lehmer code (0 .. 8! - 1) of
//              the played order of the captured chord's 8 lowest intervals
//              (0: ascending); see encode_order();
//   order_mask hidden, set by a capture: the CUSTOM mask the order was
//              taken from (0: no capture, PLAYED plays as UP).
// PLAYED (CUSTOM only; other shapes, or no order_mask, play it as UP): the
// captured intervals still in `custom` sound in the order they were played
// (the 8 lowest in their captured order, any above them after, ascending),
// each keeping its turn through inversion and voicing; intervals added by
// hand since sound after them, lowest first. Notes landing on one pitch
// sound once, at the first of their turns. VEL TILT still goes by pitch.
// Notes outside 0..127 are left out. A key's chord is fixed while it is held
// (a change of settings applies to the next key). Output notes are counted
// per pitch: a pitch two chords share goes on once and off when the last of
// them lets it go, so note offs always match. A key released before its
// strum is done drops the strummed notes not yet out.
class ChorderMidiEffect final : public MidiEffect {
public:
    enum Param : std::size_t {
        shape = 0, inversion = 1, voicing = 2, strum = 3, strum_sync = 4, strum_dir = 5, vel_tilt = 6, custom = 7,
        capture = 8, order = 9, order_mask = 10
    };
    enum Shape : int { shape_maj = 0, shape_min = 1, shape_7th = 2, shape_sus4 = 3, shape_power = 4, shape_custom = 5 };
    enum Voicing : int { voicing_close = 0, voicing_open = 1, voicing_drop2 = 2 };
    enum Direction : int { dir_up = 0, dir_down = 1, dir_played = 2 };
    static constexpr int shape_count = 6;
    static constexpr int voicing_count = 3;
    static constexpr int direction_count = 3;
    static constexpr std::size_t order_notes = 8;      // the notes the order keeps
    static constexpr std::uint32_t order_count = 40320; // 8!: order is 0 .. order_count - 1
    static constexpr int sync_count = 5; // ms, 1/64, 1/32, 1/16, 1/8
    static constexpr float max_strum_ms = 250.0f;
    static constexpr int max_interval = 24;
    static constexpr std::size_t max_notes = max_interval + 1;
    static constexpr int max_inversion = max_interval;
    static constexpr std::size_t pending_capacity = 256;
    static constexpr std::uint32_t major_mask = (1u << 3) | (1u << 6); // 0 4 7

    [[nodiscard]] static MidiFxParams defaults() noexcept;
    // "MAJ", "MIN", "7TH", "SUS4", "POWER", "CUSTOM".
    [[nodiscard]] static const char* shape_name(int shape_index) noexcept;
    // "CLOSE", "OPEN", "DROP-2".
    [[nodiscard]] static const char* voicing_name(int voicing_index) noexcept;
    // "MS", "1/64", "1/32", "1/16", "1/8".
    [[nodiscard]] static const char* sync_name(int sync_index) noexcept;
    // Grid beats between strummed notes for strum_sync 1..4 (0 for ms).
    [[nodiscard]] static double sync_beats(int sync_index) noexcept;
    // "UP", "DOWN", "PLAYED".
    [[nodiscard]] static const char* direction_name(int direction_index) noexcept;
    // The chord's intervals from the played key, ascending, after inversion
    // and voicing (may be negative, for DROP-2); returns the count.
    [[nodiscard]] static std::size_t intervals(int shape_index, std::uint32_t custom_mask, int inversion_index,
                                               int voicing_index, std::array<int, max_notes>& out) noexcept;
    // The same intervals with each one's turn in the PLAYED strum (lower
    // sounds first; equal turns go by pitch): the order of `order_mask` /
    // `order_code` for CUSTOM, the pitch's rank otherwise.
    [[nodiscard]] static std::size_t voiced(int shape_index, std::uint32_t custom_mask, int inversion_index,
                                            int voicing_index, std::uint32_t order_mask_bits, std::uint32_t order_code,
                                            std::array<int, max_notes>& out,
                                            std::array<std::uint8_t, max_notes>& turn) noexcept;
    // The chord's intervals in the order the strum plays them, for
    // `direction_index` (0 UP, 1 DOWN, 2 PLAYED).
    [[nodiscard]] static std::size_t strum_sequence(int shape_index, std::uint32_t custom_mask, int inversion_index,
                                                    int voicing_index, int direction_index,
                                                    std::uint32_t order_mask_bits, std::uint32_t order_code,
                                                    std::array<int, max_notes>& out) noexcept;
    // The order code of a chord played as `played` (its distinct intervals
    // from its lowest note, 0 .. 24, in the order played; `count` of them):
    // the Lehmer code of the order of its 8 lowest intervals among
    // themselves (0: ascending).
    [[nodiscard]] static std::uint32_t encode_order(const int* played, std::size_t count) noexcept;
    // The CUSTOM mask for a chord of `pitches` (lowest = root).
    [[nodiscard]] static std::uint32_t mask_of(const std::array<bool, 128>& pitches) noexcept;

    ChorderMidiEffect() noexcept { reset(); }
    void reset() noexcept override;
    void set_params(const MidiFxParams& params) noexcept override;
    void note(const MidiNote& in, const MidiFxTime& time, MidiNoteOut& out) noexcept override;
    void advance(const MidiFxTime& time, MidiNoteOut& out) noexcept override;
    [[nodiscard]] std::int64_t next_due() const noexcept override { return next_due_; }

    // Tests and UI.
    [[nodiscard]] bool armed() const noexcept { return armed_; }
    [[nodiscard]] bool capturing() const noexcept { return capturing_; }
    [[nodiscard]] std::size_t pending() const noexcept { return pending_count_; }

private:
    struct Held {
        std::array<std::uint8_t, max_notes> pitch{};
        std::array<bool, max_notes> sent{};
        std::uint8_t notes = 0;
        std::uint8_t count = 0; // note ons of this key not yet off
        std::uint32_t step = 0; // the key's MidiNote::step, on every note of its chord (issue #410)
    };
    struct Pending {
        std::int64_t due = 0;
        std::uint64_t order = 0;
        std::uint8_t key = 0;
        std::uint8_t index = 0;
        float velocity = 0.0f;
    };
    void send(std::uint8_t key, std::size_t index, float velocity, MidiNoteOut& out) noexcept;
    void release(std::uint8_t key, MidiNoteOut& out) noexcept;
    void finish_capture(MidiNoteOut& out) noexcept;
    void update_next() noexcept;

    // Parameters.
    int shape_ = shape_maj;
    int inversion_ = 0;
    int voicing_ = voicing_close;
    float strum_ms_ = 0.0f;
    int sync_ = 0;
    int direction_ = dir_up;
    float tilt_ = 0.0f;
    std::uint32_t custom_ = major_mask;
    std::uint32_t order_code_ = 0;
    std::uint32_t order_mask_ = 0;
    bool armed_ = false;

    std::array<Held, 128> held_{};
    std::size_t keys_down_ = 0;
    std::array<std::uint8_t, 128> out_count_{}; // per output pitch: chord notes on
    std::array<Pending, pending_capacity> pending_{};
    std::size_t pending_count_ = 0;
    std::uint64_t order_ = 0;
    std::int64_t next_due_ = midi_fx_never;
    bool capturing_ = false;
    std::array<bool, 128> captured_{};
    std::array<std::int64_t, 128> captured_at_{}; // per key: its first key down in the capture
};

// The semitone offset (issue #57, ADR 0059). Each note out moved by:
//   offset  -24 .. 24 semitones (rounded; default 0);
//   mode    0 SEMITONES (default); 1 OCTAVES: the offset snapped to the
//           nearest whole octave (-24, -12, 0, 12, 24; 6 goes to 12);
//   slide   0 .. 2000 ms (default 80; issue #323, ADR 0358): how long a
//           held note takes to slide to a new shift.
// A note pushed outside 0..127 is dropped, and so is its note off. A note
// off goes to the pitch its note on went out at, whatever the offset is
// now: each key keeps the pitches of its note ons still held (up to 8, the
// last ended first; more are dropped, with their note offs), and their
// velocities.
// Held notes follow the shift (ADR 0358): when the shift changes (its
// parameters, or their modulation once the rounded shift changes), the next
// advance() moves every held note to its key + the new shift, as GLIDE does
// (MidiNote::glide_from): the new pitch's note on, marked legato from the
// pitch it went out at, glide_frames = SLIDE (0: at once), then the old
// pitch's note off. A note whose new pitch is outside 0..127 is stopped (its
// note off); one back in range starts again, unmarked. reset() (OFF,
// BYPASS, delete) forgets the move.
class OffsetMidiEffect final : public MidiEffect {
public:
    enum Param : std::size_t { offset = 0, mode = 1, slide = 2 };
    enum Mode : int { semitones = 0, octaves = 1 };
    static constexpr int max_offset = 24;
    static constexpr std::size_t depth = 8;
    static constexpr float max_slide_ms = 2000.0f;
    static constexpr float default_slide_ms = 80.0f; // GLIDE's default TIME

    [[nodiscard]] static MidiFxParams defaults() noexcept;
    // "SEMITONES", "OCTAVES".
    [[nodiscard]] static const char* mode_name(int mode_index) noexcept;
    // The shift in semitones for an offset and mode.
    [[nodiscard]] static int shift_of(float offset_value, int mode_index) noexcept;
    // SLIDE in frames at `sample_rate`.
    [[nodiscard]] std::uint32_t slide_frames(double sample_rate) const noexcept;

    OffsetMidiEffect() noexcept { reset(); }
    void reset() noexcept override;
    void set_params(const MidiFxParams& params) noexcept override;
    void note(const MidiNote& in, const MidiFxTime& time, MidiNoteOut& out) noexcept override;
    void advance(const MidiFxTime& time, MidiNoteOut& out) noexcept override;
    [[nodiscard]] std::int64_t next_due() const noexcept override { return move_due_ ? 0 : midi_fx_never; }
    [[nodiscard]] int shift() const noexcept { return shift_; }

private:
    int shift_ = 0;
    int moved_shift_ = 0;   // the shift the held notes went out at (as of the last move)
    float slide_ms_ = default_slide_ms;
    bool move_due_ = false; // the shift changed with notes held: they move at the next advance()
    std::array<std::array<std::int16_t, depth>, 128> sent_{}; // per key: its held note ons' pitches (-1: dropped)
    std::array<std::array<float, depth>, 128> velocity_{};    // ... and velocities
    std::array<std::uint8_t, 128> held_{};                    // ... how many
    std::array<std::uint8_t, 128> over_{};                    // ... and those beyond `depth` (dropped)
    std::size_t held_total_ = 0;                              // held_ summed
};

// GLIDE (issue #179, ADR 0205): the track monophonic, with last-note
// priority, its notes slid from one to the next:
//   time  0 .. 2000 ms (default 80): how long a slide takes, whatever the
//         interval;
//   sync  0 OFF (TIME in ms); 1..7: a 1/64, 1/32, 1/16, 1/8, 1/4, 1/2 note
//         or 1 bar at the song tempo (a quarter note is a grid beat);
//   hold  0 OFF; 1 ON: a latch.
// A key down takes over: with a note sounding (held by a key, or by HOLD)
// it goes out marked legato from that note (MidiNote::glide_from), followed
// by the old note's note off; after silence it goes out plain. Releasing
// the newest key returns, legato, to the newest key still held; releasing
// the last one ends the note, unless HOLD keeps it sounding until the next
// note (which glides from it), HOLD OFF, transport STOP, STOP ALL
// (release_hold()) or PANIC. A key down on the pitch sounding keeps it.
class GlideMidiEffect final : public MidiEffect {
public:
    enum Param : std::size_t { time = 0, sync = 1, hold = 2 };
    static constexpr float max_time_ms = 2000.0f;
    static constexpr float default_time_ms = 80.0f;
    static constexpr int sync_count = 8; // OFF, 1/64 .. 1 bar

    [[nodiscard]] static MidiFxParams defaults() noexcept;
    // "OFF", "1/64", "1/32", "1/16", "1/8", "1/4", "1/2", "1 BAR".
    [[nodiscard]] static const char* sync_name(int sync_index) noexcept;
    // The slide's length in grid beats for sync 1..7 (`beats_per_bar` for 1
    // bar); 0 for OFF.
    [[nodiscard]] static double sync_beats(int sync_index, std::uint32_t beats_per_bar) noexcept;
    // The slide's length in frames now.
    [[nodiscard]] std::uint32_t glide_frames(const MidiFxTime& time) const noexcept;

    GlideMidiEffect() noexcept { reset(); }
    void reset() noexcept override;
    void set_params(const MidiFxParams& params) noexcept override;
    void note(const MidiNote& in, const MidiFxTime& time, MidiNoteOut& out) noexcept override;
    void advance(const MidiFxTime& time, MidiNoteOut& out) noexcept override;
    [[nodiscard]] std::int64_t next_due() const noexcept override { return release_due_ ? 0 : midi_fx_never; }
    void release_hold(const MidiFxTime& time, MidiNoteOut& out) noexcept override;

    // Tests and UI.
    [[nodiscard]] int sounding() const noexcept { return sounding_; }
    [[nodiscard]] bool latched() const noexcept { return sounding_ >= 0 && latched_; }
    [[nodiscard]] std::size_t keys_held() const noexcept { return stack_count_; }

private:
    void sound(std::uint8_t pitch, float velocity, const MidiFxTime& time, MidiNoteOut& out,
               std::uint32_t step = 0) noexcept;
    void end(MidiNoteOut& out) noexcept;
    void remove_key(std::uint8_t pitch) noexcept;

    float time_ms_ = default_time_ms;
    int sync_ = 0;
    bool hold_ = false;

    // The keys down, oldest first (each once), and their note ons not yet off.
    std::array<std::uint8_t, 128> stack_{};
    std::size_t stack_count_ = 0;
    std::array<std::uint8_t, 128> down_{};
    std::array<float, 128> velocity_{};
    int sounding_ = -1;    // the pitch out now (-1: none)
    bool latched_ = false; // ... kept by HOLD, no key holding it
    bool release_due_ = false; // HOLD went OFF with a note latched: it ends at the next advance()
};

// The test effect: each note out as it came in, transposed by `transpose`
// semitones (rounded; a note pushed outside 0..127 is dropped), and `delay`
// grid beats later (0: at once; else scheduled, `delay` x the beat's length
// in frames after it came in). A note off goes out at the pitch its note on
// went out at, never before it. Defaults (0, 0): each note out at once,
// unchanged.
class PassThroughMidiEffect final : public MidiEffect {
public:
    enum Param : std::size_t { transpose = 0, delay = 1 };
    static constexpr std::size_t pending_capacity = 256;

    PassThroughMidiEffect() noexcept { reset(); }
    void reset() noexcept override;
    void panic() noexcept override
    {
        ++panics_;
        reset();
    }
    void set_params(const MidiFxParams& params) noexcept override;
    void note(const MidiNote& in, const MidiFxTime& time, MidiNoteOut& out) noexcept override;
    void advance(const MidiFxTime& time, MidiNoteOut& out) noexcept override;
    [[nodiscard]] std::int64_t next_due() const noexcept override { return next_due_; }

    // Tests: notes taken in since made, PANICs, notes waiting.
    [[nodiscard]] std::uint64_t received() const noexcept { return received_; }
    [[nodiscard]] std::uint64_t panics() const noexcept { return panics_; }
    [[nodiscard]] std::size_t pending() const noexcept { return pending_count_; }

private:
    struct Pending {
        std::int64_t due = 0;
        std::uint64_t order = 0;
        MidiNote note;
    };
    void update_next() noexcept;

    int transpose_ = 0;
    double delay_beats_ = 0.0;
    std::array<std::int16_t, 128> sent_{};     // per input pitch: the pitch its note on went out at, -1: none
    std::array<std::uint8_t, 128> sent_count_{}; // ... and how many of its note ons are out (or waiting)
    std::array<std::int64_t, 128> on_due_{};   // ... and when
    std::array<Pending, pending_capacity> pending_{};
    std::size_t pending_count_ = 0;
    std::uint64_t order_ = 0;
    std::int64_t next_due_ = midi_fx_never;
    std::uint64_t received_ = 0;
    std::uint64_t panics_ = 0;
};

// Off the audio thread. nullptr for none / an unknown type.
[[nodiscard]] std::unique_ptr<MidiEffect> make_midi_effect(MidiFxType type);
[[nodiscard]] MidiFxParams default_midi_fx_params(MidiFxType type) noexcept;
// Modulation (issue #115, ADR 0143): the range and curve of parameter
// `index` of `type`, matching its MIDI FX tile's 0..1, or nullptr when it is
// not modulatable (a choice, a switch, the CUSTOM chord, unused).
[[nodiscard]] const ModParamSpec* midi_fx_mod_spec(MidiFxType type, std::size_t index) noexcept;
// Modulation sums of one chain (MidiFxChain::modulate).
// The parameters past midi_fx_mod_params (the chorder's hidden order) are
// not targets.
inline constexpr std::size_t midi_fx_mod_size = midi_fx_slot_count * midi_fx_mod_params;
static_assert(midi_fx_slot_count == midi_fx_mod_slots && midi_fx_mod_params <= midi_fx_param_count);

// One effect in a slot.
struct MidiFxUnit {
    explicit MidiFxUnit(MidiFxType t); // off the audio thread

    const MidiFxType type;
    std::unique_ptr<MidiEffect> effect;
    // Any thread (followed by a bump of the chain's change counter).
    std::atomic<bool> on{true};
    std::array<std::atomic<float>, midi_fx_param_count> params{};
};

struct MidiFxChainSnapshot {
    std::array<std::shared_ptr<MidiFxUnit>, midi_fx_slot_count> slots;
};

struct MidiFxSlotStatus {
    MidiFxType type = MidiFxType::none;
    bool on = false;
    MidiFxParams params{};
};

struct MidiFxChainStatus {
    std::array<MidiFxSlotStatus, midi_fx_slot_count> slots{};
    bool bypass = false;
};

// Where the chain's output goes (the track's instrument).
class MidiNoteSink {
public:
    virtual void midi_fx_out(const MidiNote& note, std::int64_t now) noexcept = 0;
    // A step the effect in `slot` played (or its stop), for the UI (issue #55).
    virtual void midi_fx_step(std::size_t /*slot*/, const MidiFxStep& /*step*/, std::int64_t /*now*/) noexcept {}

protected:
    ~MidiNoteSink() = default;
};

class MidiFxChain {
public:
    explicit MidiFxChain(std::size_t retire_capacity = 16);
    ~MidiFxChain();
    MidiFxChain(const MidiFxChain&) = delete;
    MidiFxChain& operator=(const MidiFxChain&) = delete;

    // Control side: any thread but the audio thread (a lock the audio
    // thread never takes). False (nothing done) for a slot out of range or
    // an invalid request. As FxChain (0078):
    // Fills `slot` with a new effect of `type` (replacing what was there;
    // none empties it). A new effect is ON.
    bool set(std::size_t slot, MidiFxType type);
    bool remove(std::size_t slot);
    // A copy (type, ON, parameters; its own state) right after `slot`; the
    // effects after it move right into the first empty slot. False if
    // `slot` is empty or no slot after it is.
    bool duplicate(std::size_t slot);
    // MOVE: swaps `slot` with its neighbour (direction -1 or +1).
    bool move(std::size_t slot, int direction);
    bool set_on(std::size_t slot, bool on);
    // NaN refused.
    bool set_param(std::size_t slot, std::size_t index, float value);
    void set_bypass(bool on) noexcept;
    // Audio thread (issue #446, PRINT FX): the effects in `slots` (a bit
    // each) of the structure taken up last switch OFF, as set_on(slot,
    // false) would, and the chain takes it up at once (as sync() at
    // time.now). The control side sees them OFF.
    void switch_off(std::uint32_t slots, const MidiFxTime& time, MidiNoteSink& sink) noexcept;
    [[nodiscard]] bool bypassed() const noexcept { return bypass_.load(std::memory_order_relaxed); }
    [[nodiscard]] MidiFxChainStatus status() const;
    [[nodiscard]] std::shared_ptr<MidiFxUnit> unit(std::size_t slot) const;

    // Control thread, never while the audio thread uses the chain
    // (Engine::prepare): prepares every effect for the rate and forgets
    // every held note (the voices are reset too); the next sync() rebuilds
    // the running chain.
    void prepare(double sample_rate);
    // Housekeeping thread: frees replaced snapshots.
    std::size_t collect() { return exchange_.collect(); }

    // Audio thread.
    // At a block's start: takes up a change (see the top of this file).
    void sync(const MidiFxTime& time, MidiNoteSink& sink) noexcept;
    // A note into the chain at time.now. Call advance() at the same time
    // after the frame's notes: what fell due on this frame may wait for it
    // (next_due() <= time.now; issue #153).
    void note(const MidiNote& n, const MidiFxTime& time, MidiNoteSink& sink) noexcept;
    // Every effect's events due by time.now, in chain order. An effect that
    // follows a modulator reads time.mod_high (issue #303).
    void advance(const MidiFxTime& time, MidiNoteSink& sink) noexcept;
    // The earliest pending event of the running chain (midi_fx_never: none).
    [[nodiscard]] std::int64_t next_due() const noexcept;
    void retime() noexcept; // every effect's (issue #339)
    // Issue #303: a running effect follows a modulator (as of the last
    // sync()); one has notes to play with it (MidiEffect::mod_wake).
    [[nodiscard]] bool follows_mod() const noexcept { return follows_mod_; }
    [[nodiscard]] bool mod_wake() const noexcept;
    // PANIC: every effect's panic(), every held note forgotten (no note
    // offs: the engine releases every voice). The effects not running
    // (OFF, or paused under BYPASS: a latched arp) get panic() too. With a
    // sink, an effect that was stepping says it stopped (midi_fx_step).
    void panic(MidiNoteSink* sink = nullptr, std::int64_t now = 0) noexcept;
    // Transport STOP and STOP ALL (ADR 0205): every running effect's
    // release_hold(), its note offs through the rest of the chain.
    void release_holds(const MidiFxTime& time, MidiNoteSink& sink) noexcept;
    // Modulation (issue #115, ADR 0143): `sums` (midi_fx_mod_size of them,
    // sums[slot * midi_fx_mod_params + p], in 0..1) are added to each slot's
    // base parameters in its type's 0..1 (midi_fx_mod_spec), clamped and
    // mapped back. The running effects get them at once (set_params), and
    // sync() keeps them when it reads the parameters again. A sum of exactly
    // 0, or a parameter the type does not modulate, keeps the base as it is.
    // nullptr: no modulation (the effects go back to their base).
    void modulate(const float* sums) noexcept;
    [[nodiscard]] bool modulated() const noexcept { return mod_on_; }
    // Issue #304 (ADR 0348): the slots with a running ARP (a bit each, as of
    // the last sync()), and the sum on the Velocity of the one in `slot` at
    // the frame of the advance() that follows (a note takes the value of its
    // own moment). Until the next modulate(), sync() or set_arp_velocity().
    [[nodiscard]] std::uint32_t arp_slots() const noexcept { return arp_slots_; }
    void set_arp_velocity(std::size_t slot, float sum) noexcept;
    // Issue #424 (ADR 0449): the grid of the running chain's ARP when it has
    // exactly one (the steps that reach the instrument are its). False: none,
    // or more than one.
    bool arp_grid(ArpMidiEffect::Grid& out) const noexcept;
    // Audio thread (issue #119, the readouts): the type in `slot` of the
    // structure taken up last and the base of its parameter `param`. False
    // for an empty slot.
    bool mod_base(std::size_t slot, std::size_t param, MidiFxType& type, float& value) const noexcept;
    // Effects running (0: notes go straight through).
    [[nodiscard]] std::size_t running() const noexcept { return count_; }
    // Notes held at a boundary (0: the input, running(): the output), per
    // pitch and in all (tests).
    [[nodiscard]] std::uint32_t held(std::size_t boundary, std::uint8_t pitch) const noexcept
    {
        return boundary <= midi_fx_slot_count && pitch < 128 ? held_[boundary].count[pitch] : 0u;
    }
    [[nodiscard]] std::uint32_t held_total(std::size_t boundary) const noexcept
    {
        return boundary <= midi_fx_slot_count ? held_[boundary].total : 0u;
    }
    // Notes the effects emitted beyond their output buffer (diagnostics).
    [[nodiscard]] std::uint64_t dropped() const noexcept;

private:
    struct Held {
        std::array<std::uint8_t, 128> count{};
        std::array<float, 128> velocity{};
        std::uint32_t total = 0;
        void clear() noexcept
        {
            count.fill(0);
            total = 0;
        }
    };
    using Units = std::array<MidiFxUnit*, midi_fx_slot_count>;

    void publish_locked();
    void changed() noexcept { changes_.fetch_add(1, std::memory_order_release); }
    [[nodiscard]] std::shared_ptr<MidiFxUnit> make_unit_locked(MidiFxType type) const;
    // Counts `n` at `boundary`, then delivers it there.
    void accept(std::size_t boundary, const MidiNote& n, const MidiFxTime& time, MidiNoteSink& sink) noexcept;
    // Into the effect at `level` (level == count_: out to the sink).
    void deliver(std::size_t level, const MidiNote& n, const MidiFxTime& time, MidiNoteSink& sink) noexcept;
    void drain(std::size_t level, const MidiFxTime& time, MidiNoteSink& sink) noexcept;
    // The parameters of `u` in `slot`, its base with the modulation sums.
    [[nodiscard]] MidiFxParams params_for(const MidiFxUnit& u, std::size_t slot) const noexcept;
    // One of them, `sum` added to its base.
    [[nodiscard]] static float param_with(const MidiFxUnit& u, std::size_t param, float sum) noexcept;

    // Control side.
    mutable Mutex mutex_;
    std::array<std::shared_ptr<MidiFxUnit>, midi_fx_slot_count> slots_;
    double rate_ = 0.0; // 0: not prepared

    SnapshotExchange<MidiFxChainSnapshot> exchange_;
    std::atomic<bool> bypass_{false};
    std::atomic<std::uint32_t> changes_{0};

    // Audio thread.
    std::uint32_t seen_ = 0;          // changes_ taken up
    bool resync_ = true;              // look again at the next sync() (prepare(), a retire that waited)
    const MidiFxChainSnapshot* retiring_ = nullptr; // replaced, waiting for room in the retire queue
    Units run_{};                     // the running chain
    std::array<std::uint8_t, midi_fx_slot_count> run_slot_{}; // ... and each one's slot
    bool bypass_run_ = false;         // BYPASS as last taken up
    const MidiFxChainSnapshot* snap_ = nullptr; // the snapshot taken up last
    std::size_t count_ = 0;
    bool follows_mod_ = false;        // issue #303
    std::uint32_t arp_slots_ = 0;     // issue #304
    std::array<Held, midi_fx_slot_count + 1> held_{};
    std::array<MidiNoteOut, midi_fx_slot_count> out_{};
    std::array<float, midi_fx_mod_size> mod_sums_{}; // issue #115
    bool mod_on_ = false;
};

} // namespace pun::engine
