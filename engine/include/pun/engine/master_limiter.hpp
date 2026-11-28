// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The master limiter (issue #51, ADR 0066): the last fixed stage on MAIN,
// after the master compressor and before the master fader. ON by default
// (ceiling -0.3 dBFS, True Peak on, lookahead 1 ms, release 50 ms).
//
// A lookahead brickwall, stereo-linked:
//   1. Detection, per frame n: the peak p[n] = max(|L[n]|, |R[n]|); with
//      True Peak on also the inter-sample peaks on both sides of n: an 8x
//      polyphase interpolator (32 taps per phase, Kaiser-windowed sinc,
//      beta 7) gives the 7 points between two frames, and a parabola
//      through the largest and its neighbours refines it. The detector runs
//      tp_half_frames (16) behind the input.
//   2. The gain it needs, g[n] = min(1, ceiling / p[n]).
//   3. Release: e[n] = min(g[n], 1 - (1 - e[n-1]) r), r = exp(-1 / (Release
//      x rate)); instant attack (the lookahead does the attack). 1 - e
//      under 1e-5 is no reduction.
//   4. Lookahead of L frames (Lookahead ms x rate): a running minimum of e
//      over W = L + 1 frames, then a moving average over the same W frames.
//      The average at frame m is <= g[m - L] (every minimum it averages
//      covers frame m - L), so the gain is down before the peak arrives and
//      moves in a straight-sided ramp over L frames: no step, no distortion
//      on transients.
//   5. The audio is delayed by the detection and the lookahead together,
//      latency = L + (True Peak ? tp_half_frames : 0) frames, multiplied by
//      the gain, and clamped at the ceiling (a safety for rounding: the
//      sample peak never exceeds it).
// Lookahead 0 is the "no lookahead" option: the gain follows each sample at
// once (no added latency without True Peak; transients are clipped-ish).
//
// While no frame needs any reduction (the release settled, the window all
// ones, the block's peak, or with True Peak its bound on the interpolated
// points, under the ceiling), a block is the delay line alone. A gain of
// exactly 1 is applied as such: material that needs no reduction comes out
// the latency late, bit for bit.
//
// ON / OFF, Lookahead and True Peak change the latency: such a change fades
// the output out (limit_switch_fade_ms), resets the limiter with the new
// setting (an empty delay line), stays silent until its first delayed frame
// and fades back in. OFF and faded: not run at all, MAIN passes bit for bit
// with no delay. Ceiling and Release apply at once (a lower ceiling ramps
// down over the lookahead like any peak; the clamp keeps the old ceiling
// until the frames gained for it have left).
//
// Gain-reduction meter: per meter window, the largest reduction and the
// one at its end in dB (take_meter), as the compressor's.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <pun/engine/fx_chain.hpp> // FxRamp

namespace pun::engine {

enum class LimitParam : std::uint8_t {
    ceiling,   // dBFS
    release,   // ms
    lookahead, // ms
};
inline constexpr std::size_t limit_param_count = 3;

struct LimitParamInfo {
    float min;
    float max;
    float def;
    const char* name;
    const char* unit;
};

// ceiling -12..0 dBFS (-0.3), release 1..1000 ms (50), lookahead 0..5 ms (1).
[[nodiscard]] const LimitParamInfo& limit_param_info(LimitParam p) noexcept;

// The True Peak detector's delay (half its interpolator), in frames.
inline constexpr std::uint32_t tp_half_frames = 16;
// The True Peak detector's oversampling: the points between two frames it
// looks at are tp_oversample - 1.
inline constexpr std::uint32_t tp_oversample = 8;
inline constexpr std::uint32_t tp_phases = tp_oversample - 1;
// The fade out and in around a latency change.
inline constexpr double limit_switch_fade_ms = 5.0;
// Below this reduction the meter reads nothing.
inline constexpr float limit_gr_meter_floor_db = 0.01f;

// Lookahead in frames at a rate (rounded), and the limiter's latency.
[[nodiscard]] std::uint32_t limit_lookahead_frames(float lookahead_ms, double sample_rate) noexcept;
[[nodiscard]] std::uint32_t limit_latency_frames(float lookahead_ms, bool true_peak, double sample_rate) noexcept;

struct MasterLimiterStatus {
    bool on = true;
    bool true_peak = true;
    std::array<float, limit_param_count> params{}; // by LimitParam
    std::uint32_t latency_frames = 0; // in use now (0: OFF); see latency()
};

class MasterLimiter {
public:
    MasterLimiter() noexcept; // the defaults, ON

    // Any thread.
    void set_on(bool on) noexcept { on_.store(on, std::memory_order_relaxed); }
    void set_true_peak(bool on) noexcept { tp_.store(on, std::memory_order_relaxed); }
    // Clamped to the parameter's range; NaN refused (false).
    bool set_param(LimitParam p, float value) noexcept;
    [[nodiscard]] bool on() const noexcept { return on_.load(std::memory_order_relaxed); }
    [[nodiscard]] bool true_peak() const noexcept { return tp_.load(std::memory_order_relaxed); }
    [[nodiscard]] float param(LimitParam p) const noexcept
    {
        return params_[static_cast<std::size_t>(p)].load(std::memory_order_relaxed);
    }
    // The delay MAIN has now, in frames (0 while OFF); after a change, from
    // the moment the limiter switched to it (the middle of the fade).
    [[nodiscard]] std::uint32_t latency() const noexcept { return latency_.load(std::memory_order_relaxed); }
    [[nodiscard]] MasterLimiterStatus status() const noexcept;

    // Control thread, never while process() runs (Engine::prepare): the
    // delay line (once per rate, for the longest lookahead), the rate; the
    // next block starts settled in the current setting.
    void prepare(double sample_rate);

    // Audio thread: one block of MAIN, in place.
    // `mod` (issue #116, ADR 0144): null, or this call's modulation sums by
    // LimitParam (0..1 space, limit_mod_spec): Ceiling and Release picked up
    // as their effective values, at once as a knob move; Lookahead is not
    // modulated, so the latency never changes with it. The engine calls it
    // once per 32-frame sub-block while they move.
    void process(float* left, float* right, std::uint32_t frames, const float* mod = nullptr) noexcept;

    // Audio thread (and tests).
    [[nodiscard]] bool running() const noexcept { return cfg_.on || phase_ != Phase::steady; }
    [[nodiscard]] float gain_reduction_db() const noexcept;
    // Audio thread (PANIC HOLD, issue #53): reset as a latency change does
    // (fade out, an empty line and no reduction, silent for the latency,
    // fade in), with the same setting. Nothing to do while OFF, or while a
    // change is already resetting it.
    void reset() noexcept;

    // Audio thread, at the end of a meter window: the window's largest
    // reduction and the reduction now (dB). True if they are to be posted
    // (as TrackCompressor::take_meter). Starts the next window.
    bool take_meter(float& max_db, float& now_db) noexcept;

private:
    struct Config {
        bool on = true;
        bool tp = true;
        std::uint32_t look = 0; // L, frames
        bool operator==(const Config&) const = default;
    };
    enum class Phase : std::uint8_t { steady, fading_out, fading_in };

    [[nodiscard]] Config wanted() const noexcept;
    void switch_to(const Config& c) noexcept;
    void run(float* left, float* right, std::uint32_t frames) noexcept;
    void pick_up(const float* mod) noexcept;

    std::atomic<bool> on_{true};
    std::atomic<bool> tp_{true};
    std::array<std::atomic<float>, limit_param_count> params_{};
    std::atomic<std::uint32_t> latency_{0};

    // The interpolator: 3 phases (1/4, 2/4, 3/4) x 16 taps, over x[n-7] ..
    // x[n+8]; the largest sum of |taps| over the phases.
    std::array<std::array<float, 2 * tp_half_frames>, tp_phases> taps_{};
    float taps_l1_ = 1.0f;

    // Control thread (prepare).
    double rate_ = 48000.0;
    std::uint32_t max_look_ = 240;
    std::uint32_t ring_ = 0;     // N: the delay line's length per side
    std::vector<float> line_;    // [left 2N][right 2N], each written twice (at w and w + N)
    std::vector<double> mins_;   // the running minimum's values (a ring of max_look_ + 1)
    std::vector<std::uint64_t> min_at_;
    std::vector<double> box_;    // the moving average's window (max_look_ + 1)
    std::uint32_t fade_frames_ = 240;

    // Audio thread.
    Config cfg_{};
    Phase phase_ = Phase::steady;
    FxRamp sw_; // the fade around a latency change (0 .. 1)
    std::uint32_t hold_ = 0; // frames of silence before the fade in (the new latency)
    float ceiling_ = 1.0f; // linear
    float clamp_ = 1.0f;   // the output clamp: the highest ceiling the frames in the line were gained for
    std::uint32_t clamp_hold_ = 0;
    float seen_ceiling_db_ = 0.0f;
    float seen_release_ms_ = 0.0f;
    double release_coef_ = 0.0;
    std::uint32_t w_ = 0;          // the line's write position, 0 .. N-1
    std::uint64_t t_ = 0;          // frames run
    double env_ = 1.0;             // e, the release envelope
    std::uint32_t min_head_ = 0;   // the minimum's ring: oldest entry, count
    std::uint32_t min_count_ = 0;
    std::uint32_t box_pos_ = 0;
    double box_sum_ = 1.0;
    std::uint32_t box_below_ = 0;  // entries in the window below 1
    float isp_prev_ = 0.0f;        // the inter-sample peak between n-1 and n
    float tp_last_l_ = 0.0f;       // the point n - 1/8, each side
    float tp_last_r_ = 0.0f;
    float gain_ = 1.0f;            // the gain on the last frame out
    float gain_min_ = 1.0f;        // this meter window
    bool posted_gr_ = false;
};

} // namespace pun::engine
