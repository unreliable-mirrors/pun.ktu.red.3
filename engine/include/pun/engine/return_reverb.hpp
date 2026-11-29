// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The REVERB on return B (issue #50, ADR 0066, 0089): Size, Decay, Pre
// (pre-delay), Damp and Width, always 100% wet (a send effect), Freeze and
// Tail on Stop. Not an FX slot: one instance, made with the engine, running
// in place on return B's bus before its Return level (like the DELAY on
// return A, return_delay.hpp). Its buffers are allocated in prepare(), sized
// for the largest Size and the longest Pre at 192 kHz, so nothing it does
// allocates.
//
// Algorithm: a 16-line feedback delay network (Jot). Per frame:
//   p      = pre-delay(in)                      stereo, 0 .. 200 ms
//   o_i    = line_i read at its length          16 lines
//   z_i    = c_i x o_i + b_i x z_i              one-pole LP per line (Damp)
//   line_i = H z / 4 + s_i x p_(i odd ? R : L) / sqrt(8)
//   wet_L  = sum over even i of t_i x o_i / sqrt(8), wet_R the odd lines
//   out    = mid / side of wet, side x Width
// H is the 16 x 16 Hadamard matrix (a fast Walsh-Hadamard transform: 64
// adds), times 1/4 it is orthogonal, and 1/4 is exact in float, so the loop
// conserves energy exactly when every c_i is 1 (Freeze). s_i and t_i are
// fixed sign patterns. The output taps the line reads (before the loop
// gains), so a change of Decay, Damp or Freeze changes how the tail decays
// from then on but never steps the output.
//
// Line lengths: 16 base lengths log-spaced from 40 to 100 ms (Size 1),
// scaled by 0.2 .. 1 (exponentially, Size 0 .. 1), each rounded to the
// nearest prime frame count (distinct: mutually prime). Size changes glide
// every line's read head (tape, like the DELAY): a one-pole of 100 ms with
// the head speed limited to 0.75 .. 1.25 (a 0.25 frame change per frame),
// read with linear interpolation (its gain is never above 1, so the loop
// stays stable while it glides). The heads land on whole frames exactly, so
// a settled reverb reads without interpolation. Pre glides the same way.
//
// Decay is the RT60 (seconds) at low frequencies: line i's gain is
// c0_i = 10^(-3 x len_i / (Decay x rate)), so the tail falls 60 dB in Decay
// seconds whatever the Size. Damp sets the RT60 at Nyquist to
// Decay x (1 - 0.95 x Damp): the one-pole's DC gain is c0_i, its Nyquist
// gain cpi_i likewise, b_i = (c0_i - cpi_i) / (c0_i + cpi_i),
// c_i = c0_i x (1 - b_i). Damp 0 is no filter.
//
// Freeze: every c_i = 1 and b_i = 0 (no loss, no damping: the tail holds,
// and can't grow since the loop is orthogonal) and the input fades out over
// 20 ms (what is played into a frozen reverb isn't added). Off: the input
// fades back in and the tail decays from where it is.
//
// Width: the output's side x Width (mid / side); 0 is mono (L == R
// exactly), 1 the full stereo. Ramped over 20 ms.
//
// Tail on Stop (on by default): on, the tail rings on when the transport
// stops. Off: at the stop the output and the loop fade out over 10 ms,
// the network forgets what it held (in O(1): reads from before the stop
// read silence), and fades back in, so what is played after the stop
// reverberates as usual.
//
// ON / OFF (on by default): crossfades the output between the return's
// input and the reverb over 20 ms; off and faded, it is not run (the return
// passes bit for bit).
//
// Denormals: every write into the lines and the pre-delay and every filter
// state below 1e-20 is flushed to 0, so a dying tail reaches exact silence
// and never runs through denormal arithmetic.
//
// Idle: with no input, once the output and the writes have stayed below
// -120 dBFS for longer than the longest line plus Pre, it stops running
// (silence in, silence out) and forgets the network; the engine stops
// mixing the return. Input wakes it. A frozen tail never goes idle.
//
// The REVERB TRACK FX (issue #218, ADR 0245; ReverbEffect in effect.hpp)
// runs the same network in a slot: prepared with its buffers sized for the
// rate in use (prepare's `size_rate`), stopped by stop() rather than by
// `playing`, reset() at once by PANIC HOLD, and copied for a move
// (copy_state_from).

#include <pun/engine/fx_chain.hpp> // FxRamp

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace pun::engine {

enum class ReverbParam : std::uint8_t {
    size,         // 0..1 (default 0.5): line lengths 0.2x .. 1x of 40 .. 100 ms
    decay,        // RT60, 0.2..20 s (default 2)
    pre_delay,    // 0..200 ms (default 10)
    damp,         // 0..1 (default 0.4): RT60 at Nyquist = Decay x (1 - 0.95 Damp)
    width,        // 0..1 (default 1): 0 mono
    freeze,       // 0 off (default), 1 on
    tail_on_stop, // 1 on (default), 0 off
};
inline constexpr std::size_t reverb_param_count = 7;

struct ReverbParamInfo {
    float min;
    float max;
    float def;
    const char* name;
    const char* unit;
};

// Range, default and name of each parameter, by ReverbParam.
[[nodiscard]] const ReverbParamInfo& reverb_param_info(ReverbParam p) noexcept;

struct ReturnReverbStatus {
    bool on = true;
    std::array<float, reverb_param_count> params{}; // by ReverbParam
};

class ReturnReverb {
public:
    static constexpr std::size_t line_count = 16;
    static constexpr double max_rate = 192000.0;
    static constexpr double min_line_ms = 40.0;  // Size 1, the shortest line
    static constexpr double max_line_ms = 100.0; // Size 1, the longest line
    static constexpr double min_scale = 0.2;     // Size 0
    static constexpr double max_pre_ms = 200.0;
    // The buffers at 192 kHz, the most (prepare sizes them for its
    // `size_rate`: a power of two above the longest line / Pre plus a margin).
    static constexpr std::uint32_t line_frames = 1u << 15;   // > 100 ms at 192 kHz (19200), per line
    // Line i starts at i x the stride: one cache line (16 floats) more than
    // the line's frames, so the 16 writes of a frame don't all fall in one
    // cache set.
    static constexpr std::uint32_t line_pad = 16;
    static constexpr std::uint32_t line_stride = line_frames + line_pad;
    static constexpr std::uint32_t pre_frames = 1u << 16;    // > 200 ms at 192 kHz (38400), per side
    static constexpr double size_glide_seconds = 0.1;  // the line heads' one-pole
    static constexpr double max_size_speed = 0.25;     // frames of length change per frame
    static constexpr double pre_glide_seconds = 0.05;
    static constexpr double max_pre_speed = 1.0;
    static constexpr double min_glide_speed = 1e-3;    // frames per frame: the glides land exactly
    static constexpr double ramp_seconds = 0.02;       // ON, Width, Freeze's input
    static constexpr double stop_fade_seconds = 0.01;  // Tail on Stop off
    static constexpr double max_damp_ratio = 0.95;     // Damp 1: RT60 at Nyquist = 0.05 x Decay
    static constexpr float silence = 1e-6f;            // -120 dBFS
    static constexpr std::uint32_t chunk = 32;

    ReturnReverb() noexcept; // the defaults, ON

    // Any thread.
    void set_on(bool on) noexcept { on_.store(on, std::memory_order_relaxed); }
    [[nodiscard]] bool on() const noexcept { return on_.load(std::memory_order_relaxed); }
    // Clamped to the parameter's range (switches rounded); NaN refused (false).
    bool set_param(ReverbParam p, float value) noexcept;
    [[nodiscard]] float param(ReverbParam p) const noexcept
    {
        return params_[static_cast<std::size_t>(p)].load(std::memory_order_relaxed);
    }
    [[nodiscard]] ReturnReverbStatus status() const noexcept;

    // Control thread, never while process() runs (Engine::prepare): the
    // buffers (sized for `size_rate` or `sample_rate`, the higher; the
    // return: once, for 192 kHz), the rate; starts silent and idle.
    void prepare(double sample_rate, double size_rate = max_rate);

    // Audio thread: one block of the return bus, in place. `has_input`: the
    // bus has sound (else it holds silence). `playing`: the transport (Tail
    // on Stop acts on its fall). True if the bus may hold sound afterwards
    // (the engine mixes it). `mod` (issue #116, ADR 0144): null, or this
    // call's modulation sums by ReverbParam (0..1 space, reverb_mod_spec; 0
    // for the switches), picked up as the effective values through the same
    // glides; once per 32-frame sub-block while they move.
    bool process(float* left, float* right, std::uint32_t frames, bool has_input, bool playing,
                 const float* mod = nullptr) noexcept;

    // Audio thread (PANIC HOLD, issue #53): from the next process(), the
    // output fades out over 10 ms with the loop cut (as Tail on Stop off),
    // then everything it held, up to the end of the fade, is forgotten
    // (O(1)) and it fades back in. Nothing to do while OFF or idle.
    void clear() noexcept { clear_ = true; }

    // Audio thread (the TRACK FX, issue #218). stop(): the transport stopped;
    // at the next process() Tail on Stop acts as on a fall of `playing`
    // (nothing to do while idle). reset(): forgets everything at once (O(1))
    // and goes idle (PANIC HOLD resets a chain's effects under its fade).
    void stop() noexcept { stop_asked_ = true; }
    void reset() noexcept;
    // Takes the state of `other`, prepared the same way (a move's crossfade):
    // its settings, glides and loop, and the part of its lines and pre-delay
    // a read can still reach (reads never move back in time, so nothing
    // older is needed). Bounded: at most the longest line plus Pre per line.
    void copy_state_from(const ReturnReverb& other) noexcept;
    // No input and nothing held: process() leaves the buffer alone.
    [[nodiscard]] bool idle() const noexcept { return idle_; }

    // Audio thread (and tests).
    [[nodiscard]] bool running() const noexcept { return running_; }
    // Line i's length in frames: where its head is / where it glides to.
    [[nodiscard]] double line_length(std::size_t i) const noexcept { return length_[i % line_count]; }
    [[nodiscard]] double line_target(std::size_t i) const noexcept { return target_[i % line_count]; }
    [[nodiscard]] double pre_delay_frames() const noexcept { return pre_; }
    [[nodiscard]] std::size_t buffer_bytes() const noexcept
    {
        return (lines_.size() + pre_buffer_.size()) * sizeof(float);
    }
    // The line lengths (whole frames, distinct primes) of a Size at a rate.
    static void line_lengths(double size, double sample_rate, std::array<std::uint32_t, line_count>& out) noexcept;

private:
    void pick_up(const float* mod = nullptr) noexcept;
    // The loop gains for the lines' lengths now: at once, or ramped
    // linearly over the coming `ramp` frames (0: at once).
    void update_gains(std::uint32_t ramp) noexcept;
    void forget() noexcept; // O(1): reads before the head are silence; filters cleared

    std::atomic<bool> on_{true};
    std::array<std::atomic<float>, reverb_param_count> params_{};

    // Audio thread.
    std::vector<float> lines_;      // [line_count][line_stride_]
    std::vector<float> pre_buffer_; // [left pre_frames_][right pre_frames_]
    std::uint32_t line_frames_ = line_frames; // per line, a power of two (prepare)
    std::uint32_t line_stride_ = line_stride;
    std::uint32_t pre_frames_ = pre_frames;   // per side, a power of two
    double rate_ = 48000.0;
    std::uint32_t ramp_frames_ = 960;
    std::uint32_t fade_frames_ = 480;
    double size_a_ = 0.0; // per frame
    double pre_a_ = 0.0;
    std::int64_t head_ = 0;       // the absolute frame written next (lines and pre-delay)
    std::int64_t valid_from_ = 0; // reads before this are silence
    std::array<double, line_count> length_{};
    std::array<double, line_count> target_{};
    double pre_ = 0.0;
    double pre_target_ = 0.0;
    float last_size_ = -1.0f; // the Size the targets were computed for
    // The loop gains, from the lengths, Decay, Damp and Freeze.
    std::array<float, line_count> gain_{}; // c_i
    std::array<float, line_count> pole_{}; // b_i
    std::array<float, line_count> lp_{};   // z_i
    std::array<float, line_count> gain_step_{}; // per frame, while ramping
    std::array<float, line_count> pole_step_{};
    std::array<float, line_count> gain_end_{};  // where the ramp lands
    std::array<float, line_count> pole_end_{};
    bool gains_ramping_ = false;
    float gains_decay_ = -1.0f;
    float gains_damp_ = -1.0f;
    bool gains_frozen_ = false;
    bool gains_stale_ = true;
    bool primed_ = false;
    bool running_ = false;
    bool idle_ = true;
    bool was_playing_ = false;
    bool stopping_ = false;
    bool clear_ = false;          // clear() asked
    bool stop_asked_ = false;     // stop() asked
    bool clearing_ = false;       // ... fading out: forget up to the fade's end
    std::int64_t stop_from_ = 0;
    std::uint64_t quiet_frames_ = 0;
    FxRamp wet_;   // ON: 0..1
    FxRamp width_;
    FxRamp input_; // Freeze: 1 .. 0
    FxRamp kill_;  // Tail on Stop off: 1 .. 0 .. 1
};

} // namespace pun::engine
