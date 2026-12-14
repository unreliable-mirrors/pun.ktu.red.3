// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// CHOP (issue #337, ADR 0369): a rhythmic gate as a TRACK FX slot effect,
// EffectType::chop. 16 on / off steps on the bar grid chop the sound.
//
// Parameters (EffectParams indices; the slot's Mix is the chain's, default 1):
//   0 rate     the length of a step, 0..5: 1/8, 1/8T, 1/16 (default), 1/16T,
//              1/32, 1/32T (rate_beats(), rate_name())
//   1 pattern  which steps play: 0 USER, the steps below; 1..8 the presets
//              (default 1; preset_steps(), pattern_name())
//   2 steps    USER's 16 steps as one whole number, 0..65535: bit k is step
//              k + 1, set = on (a float holds them all exactly, so one store
//              sets the whole pattern). Default: the first preset's
//   3 depth    0..1 (default 1): how far an off step goes down; 0 is
//              bit-exact pass-through
//   4 smooth   0.5..50 ms (default 5): how long an edge takes
//   5 swing    0..0.75 (default 0): every second step is late by this part of
//              a step (1/3: a triplet feel)
//   6, 7       unused
// Out-of-range values are clamped (choices rounded); NaN keeps the default.
// All but steps are modulatable: RATE and PATTERN as choices, rounded to the
// nearest (the pattern as a whole, never per step), DEPTH and SWING
// linearly, SMOOTH log.
//
// Editing the pattern (any control thread): store `steps`, then set PATTERN
// to USER. Going from a preset to USER, store the preset's steps with the
// edit first: they aren't heard until PATTERN is USER. The audio thread reads
// the parameters (atomics) at the next block's start; nothing is swapped,
// locked or allocated.
//
// Time: the bar grid's (ADR 0061), so it also runs while the transport is
// stopped. The pattern starts on the bar line the transport last started on,
// or where the meter last changed if that is later (ADR 0327). It loops over
// the most whole bars its 16 steps fill, at least one (loop_steps()), and
// starts again there, so it always meets the bar lines:
//   4/4: 1/8 2 bars; 1/16 1 bar; 1/8T 1 bar (steps 13..16 don't play);
//        1/16T 1 bar (16 steps, then 1..8 again); 1/32 and 1/32T 1 bar
//        (2 and 3 times through).
//   3/4: 1/8 2 bars and 1/16 1 bar (12 steps); 1/8T 1 bar (9 steps); the
//        shorter ones 1 bar, starting the pattern again after 16.
// The steps are placed by the grid's beats inside a block too (BeatSegment),
// so a tempo or meter change in mid-block, or any block size, gives the same
// edges.
//
// The edges: from the step's first frame the gain moves to the step's own
// over SMOOTH, or over the whole step when that is shorter (so each step
// gets there), along a smoothstep. A change on the way (a tapped step, a new
// RATE, a jump) goes on from the gain it has: nothing jumps. DEPTH ramps over
// ramp_seconds. A step that is on passes the input bit for bit.
//
// No latency, no tail. The chain goes on running it on a silent bus
// (fx_chain.hpp), so the step is shown and the gain is right when sound
// comes back. playing_step() is the read-out (Engine::track_fx_step).
//
// Real time (ADR 0003): nothing here allocates, after construction either.

#include <pun/engine/effect.hpp>
#include <pun/engine/fx_chain.hpp> // FxRamp

#include <array>
#include <cstddef>
#include <cstdint>

namespace pun::engine {

class ChopEffect final : public Effect {
public:
    static constexpr std::size_t rate = 0;
    static constexpr std::size_t pattern = 1;
    static constexpr std::size_t steps = 2;
    static constexpr std::size_t depth = 3;
    static constexpr std::size_t smooth = 4;
    static constexpr std::size_t swing = 5;

    static constexpr int step_count = 16;
    static constexpr int rate_count = 6;
    static constexpr int default_rate = 2; // 1/16
    static constexpr int pattern_user = 0;
    static constexpr int preset_count = 8;
    static constexpr int pattern_count = preset_count + 1;
    static constexpr int default_pattern = 1;
    static constexpr float max_steps = 65535.0f;
    static constexpr float default_depth = 1.0f;
    static constexpr float min_smooth_ms = 0.5f;
    static constexpr float max_smooth_ms = 50.0f;
    static constexpr float default_smooth_ms = 5.0f;
    static constexpr float max_swing = 0.75f;
    static constexpr double ramp_seconds = 0.005; // DEPTH

    // A step's length in grid beats (quarter notes); "1/8", "1/8T", ...
    [[nodiscard]] static double rate_beats(int rate_index) noexcept;
    [[nodiscard]] static const char* rate_name(int rate_index) noexcept;
    // "USER", then the presets' names; "?" out of range.
    [[nodiscard]] static const char* pattern_name(int pattern_index) noexcept;
    // A preset's steps (1..8), bit k = step k + 1; 0 for any other index.
    [[nodiscard]] static std::uint16_t preset_steps(int pattern_index) noexcept;
    // The choices and the steps that parameters mean: rounded and clamped.
    [[nodiscard]] static int rate_of(const EffectParams& params) noexcept;
    [[nodiscard]] static int pattern_of(const EffectParams& params) noexcept;
    [[nodiscard]] static std::uint16_t user_steps_of(const EffectParams& params) noexcept;
    // The steps that play: USER's, or the preset's.
    [[nodiscard]] static std::uint16_t steps_of(const EffectParams& params) noexcept;

    // How many steps the pattern's loop has (above); more than 16 plays the
    // pattern from its start again, fewer leaves the last ones out.
    [[nodiscard]] static int loop_steps(int rate_index, std::uint32_t beats_per_bar) noexcept;
    // The step that plays `beat` beats after the pattern's start (negative:
    // before it), and the beats where it begins and ends, swing included.
    struct Place {
        int step = 0; // 0..15
        double begin = 0.0;
        double end = 0.0;
    };
    [[nodiscard]] static Place place(double beat, int rate_index, std::uint32_t beats_per_bar,
                                     double swing_amount) noexcept;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override;
    void set_params(const EffectParams& params) noexcept override;
    void set_time(const EffectTime& time) noexcept override { time_ = time; }
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override { return 0; }
    void copy_state_from(const Effect& other) noexcept override;
    [[nodiscard]] FxPlayingStep playing_step() const noexcept override { return playing_; }

private:
    void run(float* left, float* right, std::uint32_t from, std::uint32_t to, float target, float move) noexcept;

    double rate_hz_ = 48000.0;
    std::uint32_t ramp_frames_ = 240;

    // The settings, for the next process().
    int rate_ = default_rate;
    std::uint16_t steps_ = 0;
    double smooth_frames_ = 240.0;
    double swing_ = 0.0;
    EffectTime time_{};

    // State.
    bool primed_ = false;  // false after reset: jump to the playing step and to DEPTH
    float open_ = 1.0f;    // 0 closed .. 1 open, before the smoothstep
    FxRamp depth_;
    FxPlayingStep playing_; // at the last frame processed
};

} // namespace pun::engine
