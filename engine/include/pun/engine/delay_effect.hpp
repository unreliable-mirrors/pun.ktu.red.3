// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// DELAY as a TRACK FX (issue #217, ADR 0245): the return delay's sound
// (ADR 0090; ReturnDelay, removed by #221) in a slot. The same DSP: a stereo delay with
// feedback, HP and LP on the repeats and PING / ST; the slot's Mix is its
// dry / wet (a new DELAY's Mix is 30%: default_effect_mix).
//
// Parameters (EffectParams indices):
//   0 time_mode     0 synced (default), 1 FREE
//   1 rate          0..14, the 15 synced times as one list: 1/2, 1/2T, 1/2D,
//                   1/4, 1/4T, 1/4D, 1/8, 1/8T, 1/8D (8, the default), 1/16,
//                   1/16T, 1/16D, 1/32, 1/32T, 1/32D (TREMOLO's divisions x
//                   feels: index = division x 3 + feel)
//   2 free_ms       FREE time, 1..2000 ms (default 375)
//   3 feedback      0..0.95 (default 0.35)
//   4 hp_hz         20..20000 Hz (default 80); 20 is OFF
//   5 lp_hz         20..20000 Hz (default 8000); 20000 is OFF
//   6 ping_pong     0 ST (default), 1 PING
//   7 tail_on_stop  1 on (default), 0 off
// Out-of-range values are clamped (choices rounded); NaN keeps the default.
//
// Output: the repeats alone (wet); the chain blends them with the input by
// the slot's Mix. Signal flow per side (ST), as the return delay's:
//   y   = LP(HP(read(delay)))          the repeat, filtered
//   out = y
//   buf = in + sat(Fdbk x y)           written at the head
// PING: the input's mono sum into the left line only, the loop crossed.
//
// Time: synced = the rate's cycle beats / the grid's beats per frame
// (EffectTime), following the tempo, also while stopped; FREE = ms. Clamped
// to 1..2000 ms. A change glides as tape (a 50 ms one-pole on the read
// head, at most 1 frame per frame), read with 4-point Hermite; never a jump.
//
// Memory: the lines (one per side) are allocated in prepare(), on the
// control side, for the rate in use: the next power of two above 2000 ms
// plus 8 frames (131072 frames per side at 48 kHz, 1 MB per instance; 2 MB
// at 96 kHz). The chain prepares an effect as it makes it, so the audio
// thread never allocates; an empty slot holds no delay memory.
//
// The tail: tail_frames() is endless while the lines hold sound, 0 once idle
// (with no input, the output and the writes under -120 dBFS for longer than
// the time: the lines are forgotten in O(1)); so the chain runs it on a
// silent bus while it rings and rests after.
//
// Tail on Stop (on by default): on, the repeats ring on when the transport
// stops (EffectTime::playing falls). Off: at the stop the output and the
// feedback fade out over 10 ms, what came before the stop is forgotten
// (O(1)), and it fades back in, so what is played after the stop echoes.
//
// reset() (turned back ON, PANIC HOLD: FxChain::reset_effects) forgets
// everything in O(1): silence, the filters cleared, the time jumping to its
// setting. BYPASS and OFF are the chain's fade.

#include <pun/engine/effect.hpp>
#include <pun/engine/fx_chain.hpp> // FxRamp

#include <cstddef>
#include <cstdint>
#include <vector>

namespace pun::engine {

class DelayEffect final : public Effect {
public:
    static constexpr std::size_t time_mode = 0;
    static constexpr std::size_t rate = 1;
    static constexpr std::size_t free_ms = 2;
    static constexpr std::size_t feedback = 3;
    static constexpr std::size_t hp_hz = 4;
    static constexpr std::size_t lp_hz = 5;
    static constexpr std::size_t ping_pong = 6;
    static constexpr std::size_t tail_on_stop = 7;

    static constexpr int rate_count = 15;
    static constexpr int default_rate = 8; // 1/8D
    static constexpr float min_ms = 1.0f;
    static constexpr float max_ms = 2000.0f;
    static constexpr float default_ms = 375.0f;
    static constexpr float max_feedback = 0.95f;
    static constexpr float default_feedback = 0.35f;
    static constexpr float min_hz = 20.0f;
    static constexpr float max_hz = 20000.0f;
    static constexpr float default_hp_hz = 80.0f;
    static constexpr float default_lp_hz = 8000.0f;
    static constexpr float default_mix = 0.3f;
    static constexpr double glide_seconds = 0.05;   // the read head's one-pole
    static constexpr double max_glide_speed = 1.0;  // frames of delay change per frame
    static constexpr double ramp_seconds = 0.02;    // Fdbk, PING, filter OFF
    static constexpr double cutoff_glide_seconds = 0.01;
    static constexpr double stop_fade_seconds = 0.01; // Tail on Stop off
    static constexpr float silence = 1e-6f;           // -120 dBFS
    static constexpr std::uint32_t chunk = 32;

    // The rate's cycle, in grid beats (quarter notes), and its name ("1/8D").
    [[nodiscard]] static double rate_beats(int rate_index) noexcept;
    [[nodiscard]] static const char* rate_name(int rate_index) noexcept;
    // The time in ms of `params` at `tempo_bpm` (synced or FREE), clamped
    // to 1..2000 (for the tiles).
    [[nodiscard]] static double time_ms(const EffectParams& params, double tempo_bpm) noexcept;
    // Frames per side of the lines at `sample_rate` (a power of two).
    [[nodiscard]] static std::uint32_t line_frames(double sample_rate) noexcept;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override;
    void set_params(const EffectParams& params) noexcept override;
    void set_time(const EffectTime& time) noexcept override;
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override { return s_.idle ? 0 : endless_tail; }
    // Takes the other's settings and state, and copies the part of its
    // lines a read can reach (the longest time back from its head; nothing
    // older than what it holds): at most 2000 ms per side.
    void copy_state_from(const Effect& other) noexcept override;

    // Tests: where the head is and where it glides to (frames), idle, the
    // lines' size.
    [[nodiscard]] double delay_frames() const noexcept { return s_.delay; }
    [[nodiscard]] double target_frames() const noexcept { return s_.target; }
    [[nodiscard]] bool idle() const noexcept { return s_.idle; }
    [[nodiscard]] std::size_t buffer_bytes() const noexcept
    {
        return (line_[0].size() + line_[1].size()) * sizeof(float);
    }

private:
    struct Svf { // one 2-pole TPT state-variable filter, one side
        float ic1 = 0.0f;
        float ic2 = 0.0f;
    };
    // Everything copy_state_from() takes (all but the lines).
    struct State {
        // Settings (set_params / set_time).
        bool free = false;
        int rate_index = default_rate;
        float ms = default_ms;
        float feedback = default_feedback;
        float hp_hz = default_hp_hz;
        float lp_hz = default_lp_hz;
        bool ping = false;
        bool tail_on_stop = true;
        EffectTime time{};
        double last_beats_per_frame = 0.0;
        bool was_playing = false;
        bool stop_pending = false; // the transport stopped since the last process()

        std::int64_t head = 0;       // the absolute frame written next
        std::int64_t valid_from = 0; // reads before this are silence
        double delay = 18000.0;
        double target = 18000.0;
        bool primed = false;  // the head has its time (false after reset: jump to it)
        bool idle = true;
        bool stopping = false;      // Tail on Stop off: fading out
        std::int64_t stop_from = 0; // ... forgetting what came before this
        std::uint64_t quiet_frames = 0; // frames below `silence` in and out
        FxRamp feedback_ramp;
        FxRamp ping_ramp; // 0 ST .. 1 PING
        FxRamp hp_on;     // 0 OFF .. 1
        FxRamp lp_on;
        FxRamp kill;      // Tail on Stop off: 1 .. 0 .. 1
        double hp_oct = 0.0; // the cutoffs, glided (log2 Hz)
        double lp_oct = 0.0;
        Svf hp[2];
        Svf lp[2];
    };

    void pick_up() noexcept;
    void forget() noexcept; // O(1): reads before the head are silence; filters cleared
    [[nodiscard]] float tap(std::int64_t index, int side) const noexcept;
    [[nodiscard]] float read(double position, int side) const noexcept;

    // The lines, one per side (line_frames_ each).
    std::vector<float> line_[2];
    std::uint32_t line_frames_ = 0;
    std::uint32_t mask_ = 0;

    double rate_ = 48000.0;
    double max_frames_ = 96000.0;
    double min_frames_ = 48.0;
    std::uint32_t ramp_frames_ = 960;
    std::uint32_t fade_frames_ = 480;
    double glide_a_ = 0.0;   // per frame
    double cutoff_a_ = 0.0;  // per chunk

    State s_;
};

} // namespace pun::engine
