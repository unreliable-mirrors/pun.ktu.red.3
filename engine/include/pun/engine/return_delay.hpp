// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The DELAY on return A (issue #49, ADR 0066, 0089): a stereo delay with
// feedback, HP and LP on the repeats, Mix, and PING / ST. Not an FX slot:
// one instance, made with the engine, running in place on return A's bus
// before its Return level. Its buffer is allocated in prepare(), sized for
// the longest time at the highest rate, so nothing it does allocates.
//
// Time: synced to the bar grid (the default, 1/8D; the divisions and feels
// are the tremolo's, ADR 0079: 1/2 .. 1/32, straight / triplet / dotted)
// or FREE, 1 .. 2000 ms. Synced time is cycle beats / the grid's beats per
// frame (EffectTime), so it follows the tempo, also while the transport is
// stopped. Clamped to 1 .. 2000 ms either way.
//
// Time changes (a tempo change, a new division, the FREE knob) are a tape
// glide: the read head's delay (in frames, fractional, read with 4-point
// Hermite interpolation) follows the target through a one-pole of 50 ms,
// with its speed limited to 1 frame per frame (the read head runs between
// 0x and 2x: at most an octave up while the time shortens, down to a stop
// while it grows). The read position never jumps, so a change bends the
// pitch of the repeats for a moment and never clicks. Within 1e-6 frames of
// the target it lands on it exactly.
//
// Signal flow per side (ST):
//   y   = LP(HP(read(delay)))          the repeat, filtered
//   wet = y
//   buf = in + sat(Fdbk x y)           written at the head
//   out = in + Mix x (wet - in)        (Mix 1, the default: wet only)
// PING (ping-pong): the input's mono sum, (L + R) / 2, goes into the left
// line only, and the loop crosses: left's repeat feeds the right line and
// right's the left. A mono impulse comes back left, right, left ...
// Switching PING <-> ST crossfades the two routings of the writes over
// 20 ms (both are linear, so the blend is too).
//
// Filters: HP and LP are 2-pole TPT state-variable filters (Butterworth,
// Q 0.707, 12 dB / octave), in the loop: repeat n has been through them n
// times. HP at its minimum (20 Hz) and LP at its maximum (20 kHz) are OFF:
// each crossfades between its output and its input over 20 ms (a
// near-transparent filter into no filter: no step). The cutoffs glide in
// octaves through a one-pole of 10 ms, stepped per chunk of 32 frames.
//
// Feedback: 0 .. 0.95 (never 1). sat() is linear up to |x| = 1 and then
// 1 + tanh(|x| - 1), ceiling 2: below full scale the decay is exactly
// Fdbk per repeat (times the filters), and the loop can't run away. Tiny
// filter states are flushed to 0 (no denormals).
//
// Tail on Stop (on by default): on, the repeats ring on when the transport
// stops. Off: at the stop the delay fades its output and its feedback out
// over 10 ms, forgets what it held (in O(1): reads from before the stop
// read silence), and fades back in, so what is played after the stop
// echoes as usual.
//
// ON / OFF (on by default): crossfades the output between the return's
// input and the delay over 20 ms; off and faded, it is not run (the return
// passes bit for bit). Mix and Fdbk ramp linearly over 20 ms.
//
// Idle: with no input, once the output and the writes have stayed below
// -120 dBFS for longer than the time, the delay stops running (silence in,
// silence out, nothing read or written) and forgets its buffer; the engine
// stops mixing the return. Input wakes it.

#include <pun/engine/effect.hpp> // EffectTime
#include <pun/engine/fx_chain.hpp> // FxRamp

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace pun::engine {

enum class DelayParam : std::uint8_t {
    time_mode,    // 0 synced (default), 1 FREE
    division,     // 0..4: 1/2, 1/4, 1/8 (default), 1/16, 1/32
    feel,         // 0 straight, 1 triplet, 2 dotted (default)
    free_ms,      // FREE time, 1..2000 ms (default 375)
    feedback,     // 0..0.95 (default 0.35)
    hp_hz,        // 20..20000 Hz (default 80); 20 is OFF
    lp_hz,        // 20..20000 Hz (default 8000); 20000 is OFF
    mix,          // 0..1 (default 1: wet only)
    ping_pong,    // 0 ST (default), 1 PING
    tail_on_stop, // 1 on (default), 0 off
};
inline constexpr std::size_t delay_param_count = 10;

struct DelayParamInfo {
    float min;
    float max;
    float def;
    const char* name;
    const char* unit;
};

// Range, default and name of each parameter, by DelayParam.
[[nodiscard]] const DelayParamInfo& delay_param_info(DelayParam p) noexcept;

struct ReturnDelayStatus {
    bool on = true;
    std::array<float, delay_param_count> params{}; // by DelayParam
    float time_ms = 0.0f;   // the time it is gliding to (the target), ms
    const char* division_name = ""; // "1/8D" (synced)
};

class ReturnDelay {
public:
    static constexpr double min_ms = 1.0;
    static constexpr double max_ms = 2000.0;
    static constexpr double max_rate = 192000.0;
    static constexpr std::uint32_t buffer_frames = 1u << 19; // > 2000 ms at 192 kHz (384000), per side
    static constexpr float max_feedback = 0.95f;
    static constexpr float min_hz = 20.0f;
    static constexpr float max_hz = 20000.0f;
    static constexpr double glide_seconds = 0.05;   // the read head's one-pole
    static constexpr double max_glide_speed = 1.0;  // frames of delay change per frame
    static constexpr double ramp_seconds = 0.02;    // Mix, Fdbk, ON, PING, filter OFF
    static constexpr double cutoff_glide_seconds = 0.01;
    static constexpr double stop_fade_seconds = 0.01; // Tail on Stop off
    static constexpr float silence = 1e-6f;           // -120 dBFS
    static constexpr std::uint32_t chunk = 32;

    ReturnDelay() noexcept; // the defaults, ON

    // Any thread.
    void set_on(bool on) noexcept { on_.store(on, std::memory_order_relaxed); }
    [[nodiscard]] bool on() const noexcept { return on_.load(std::memory_order_relaxed); }
    // Clamped to the parameter's range (switches rounded); NaN refused (false).
    bool set_param(DelayParam p, float value) noexcept;
    [[nodiscard]] float param(DelayParam p) const noexcept
    {
        return params_[static_cast<std::size_t>(p)].load(std::memory_order_relaxed);
    }
    [[nodiscard]] ReturnDelayStatus status(double tempo_bpm) const noexcept;
    // The synced time in ms of a division and feel at a tempo.
    [[nodiscard]] static double synced_ms(int division, int feel, double tempo_bpm) noexcept;

    // Control thread, never while process() runs (Engine::prepare): the
    // buffer (once, for the highest rate), the rate; starts silent and idle.
    void prepare(double sample_rate);

    // Audio thread: one block of the return bus, in place. `has_input`: the
    // bus has sound (else it holds silence). `time`: the grid over the
    // block. `playing`: the transport (Tail on Stop acts on its fall).
    // `mod` (issue #116, ADR 0144): null, or this call's modulation sums by
    // DelayParam (0..1 space, mod_params.hpp delay_mod_spec; 0 for the
    // choices): the continuous parameters are picked up as their effective
    // values, through the same glides and ramps. The engine calls it once per
    // 32-frame sub-block while they move.
    // True if the bus may hold sound afterwards (the engine mixes it).
    bool process(float* left, float* right, std::uint32_t frames, bool has_input, const EffectTime& time,
                 bool playing, const float* mod = nullptr) noexcept;

    // Audio thread (PANIC HOLD, issue #53): from the next process(), the
    // output fades out over 10 ms with the loop cut (as Tail on Stop off),
    // then everything it held, up to the end of the fade, is forgotten
    // (O(1)) and it fades back in. Nothing to do while OFF or idle.
    void clear() noexcept { clear_ = true; }

    // Audio thread (and tests).
    [[nodiscard]] bool running() const noexcept { return running_; }
    [[nodiscard]] double delay_frames() const noexcept { return delay_; }        // where the head is
    [[nodiscard]] double target_frames() const noexcept { return target_; }      // where it glides to
    [[nodiscard]] std::size_t buffer_bytes() const noexcept { return buffer_.size() * sizeof(float); }

private:
    struct Svf { // one 2-pole TPT state-variable filter, one side
        float ic1 = 0.0f;
        float ic2 = 0.0f;
    };

    void pick_up(const EffectTime& time, const float* mod) noexcept;
    void forget() noexcept; // O(1): reads before the head are silence; filters cleared
    [[nodiscard]] float tap(std::int64_t index, int side) const noexcept;
    [[nodiscard]] float read(double position, int side) const noexcept;

    std::atomic<bool> on_{true};
    std::array<std::atomic<float>, delay_param_count> params_{};

    // Audio thread.
    std::vector<float> buffer_; // [left buffer_frames][right buffer_frames]
    double rate_ = 48000.0;
    double max_frames_ = 96000.0;
    double min_frames_ = 48.0;
    std::uint32_t ramp_frames_ = 960;
    std::uint32_t fade_frames_ = 480;
    double glide_a_ = 0.0;   // per frame
    double cutoff_a_ = 0.0;  // per chunk
    std::int64_t head_ = 0;       // the absolute frame written next
    std::int64_t valid_from_ = 0; // reads before this are silence
    double delay_ = 9000.0;
    double target_ = 9000.0;
    double last_beats_per_frame_ = 0.0;
    bool primed_ = false;  // the head has its time (false after prepare: jump to it)
    bool running_ = false;
    bool idle_ = true;
    bool was_playing_ = false;
    bool stopping_ = false;          // Tail on Stop off: fading out
    std::int64_t stop_from_ = 0;     // ... forgetting what came before this
    bool clear_ = false;             // clear() asked (PANIC HOLD)
    bool clearing_ = false;          // ... fading out: forget up to the fade's end
    std::uint64_t quiet_frames_ = 0; // frames below `silence` with no input
    FxRamp wet_;      // ON: 0..1
    FxRamp mix_;
    FxRamp feedback_;
    FxRamp ping_;     // 0 ST .. 1 PING
    FxRamp hp_on_;    // 0 OFF .. 1
    FxRamp lp_on_;
    FxRamp kill_;     // Tail on Stop off: 1 .. 0 .. 1
    double hp_oct_ = 0.0; // the cutoffs, glided (log2 Hz)
    double lp_oct_ = 0.0;
    float hp_target_ = 80.0f;
    float lp_target_ = 8000.0f;
    Svf hp_[2];
    Svf lp_[2];
};

} // namespace pun::engine
