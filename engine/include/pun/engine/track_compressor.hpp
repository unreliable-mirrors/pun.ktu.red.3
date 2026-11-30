// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The track compressor (issue #47, ADR 0067): a fixed stage at the end of
// every track's channel, after the TRACK FX chain (fx_chain.hpp) and before
// Level / Pan / MUTE (track_channel.hpp). (The PRE sends tapped the bus
// after it until ADR 0245.) Not an FX slot: one instance per track, made with
// the engine, so turning it on allocates nothing.
//
// Off by default. While OFF (and faded out) it is not run at all: the bus
// passes untouched, bit for bit.
//
// Detector: feed-forward, peak, stereo-linked. Per frame the level is the
// louder side's absolute sample, max(|L|, |R|), in dBFS; the gain computer
// turns it into a target gain reduction (dB, >= 0) on the static curve
// below; the reduction is smoothed in the dB domain by a branching
// one-pole (attack while the target is above it, release while below):
//   gr = target + a (gr - target),  a = exp(-1 / (time * rate)),
// so after a step the reduction covers 1 - 1/e (63.2%) of the way in the
// Attack (or Release) time. Both sides get the same gain (the image stays
// put). No lookahead (the master limiter's job, ADR 0066).
//
// Static curve, soft knee of width W dB around the threshold T (Giannoulis,
// Massberg and Reiss 2012), with slope s = 1 - 1 / Ratio and d = level - T:
//   2d <= -W:      gr = 0
//   |2d| < W:      gr = s (d + W/2)^2 / (2W)
//   2d >= W:       gr = s d
// W = 0 is a hard knee. The curve is continuous and so is its slope.
//
// Gain = 10^((makeup - gr) / 20), on both sides.
// AUTO makeup: makeup = (1 - 1 / Ratio) x (-T) dB, the reduction a 0 dBFS
// level gets on the hard-knee curve: a held full-scale peak comes out at
// 0 dBFS again, and everything below it is raised. While AUTO is on the
// Makeup knob is ignored (it keeps its value for when AUTO goes off).
//
// Smoothing (nothing clicks): Thresh, Ratio (as s), Knee and the applied
// makeup (dB) ramp linearly per frame to a new value over the smoothing
// time (EngineConfig::channel_smoothing_ms, 20 ms), as the channel's
// Level. Attack and Release only set the smoother's speed: they take
// effect at once, and the reduction itself never jumps. ON / OFF
// crossfades over the same time: gain = 1 + w (gain - 1), w ramping
// 0 <-> 1; a settled w of 1 uses the gain as it is. Turning it on from
// fully off starts with no reduction and the current settings (no ramps).
//
// A silent bus: nothing to process (the output stays silent), the
// reduction releases by the frames' worth and the ramps move on.
//
// Gain-reduction meter (issue #47): per meter window, the largest
// reduction and the one at the window's end, in dB, posted by the engine
// as a MeterEvent with slot MeterEvent::compressor_gr (event.hpp); only
// while it reduces (more than comp_gr_meter_floor_db), plus one 0 / 0
// when it stops or is turned off.

#include <pun/engine/fx_chain.hpp> // FxRamp

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace pun::engine {

enum class CompParam : std::uint8_t {
    threshold, // dBFS
    ratio,     // :1
    attack,    // ms
    release,   // ms
    makeup,    // dB
    knee,      // dB (width)
};
inline constexpr std::size_t comp_param_count = 6;

struct CompParamInfo {
    float min;
    float max;
    float def;
    const char* name;
    const char* unit;
};

// Range, default and name of each parameter, by CompParam:
//   threshold -60..0 dBFS (-18), ratio 1..20 (4), attack 0.1..100 ms (10),
//   release 5..2000 ms (100), makeup 0..24 dB (0), knee 0..24 dB (6).
[[nodiscard]] const CompParamInfo& comp_param_info(CompParam p) noexcept;

// Below this reduction the meter reads nothing (the smoother's tail).
inline constexpr float comp_gr_meter_floor_db = 0.01f;

// The static curve above: the target reduction (dB, >= 0) for a level in
// dBFS. `ratio` >= 1, `knee_db` >= 0.
[[nodiscard]] float comp_gain_reduction_db(float level_db, float threshold_db, float ratio, float knee_db) noexcept;
// AUTO makeup in dB: (1 - 1 / ratio) x (-threshold_db).
[[nodiscard]] float comp_auto_makeup_db(float threshold_db, float ratio) noexcept;

struct TrackCompressorStatus {
    bool on = false;
    bool auto_makeup = false;
    std::array<float, comp_param_count> params{}; // by CompParam
    float makeup_applied_db = 0.0f;               // AUTO's value, or the Makeup knob
};

class TrackCompressor {
public:
    TrackCompressor() noexcept; // the defaults, OFF

    // Any thread.
    void set_on(bool on) noexcept { on_.store(on, std::memory_order_relaxed); }
    void set_auto_makeup(bool on) noexcept { auto_.store(on, std::memory_order_relaxed); }
    // Clamped to the parameter's range; NaN refused (false).
    bool set_param(CompParam p, float value) noexcept;
    [[nodiscard]] bool on() const noexcept { return on_.load(std::memory_order_relaxed); }
    [[nodiscard]] bool auto_makeup() const noexcept { return auto_.load(std::memory_order_relaxed); }
    [[nodiscard]] float param(CompParam p) const noexcept
    {
        return params_[static_cast<std::size_t>(p)].load(std::memory_order_relaxed);
    }
    [[nodiscard]] TrackCompressorStatus status() const noexcept;

    // Control thread, never while process() runs (Engine::prepare): the
    // rate and the smoothing time in frames; the next block starts settled
    // (OFF: not running; ON: running, no reduction yet).
    void prepare(double sample_rate, std::uint32_t ramp_frames) noexcept;

    // Audio thread: one block of the bus, in place. `has_input`: the bus
    // has sound this block (else it holds silence and is not touched).
    // `mod` (issue #116, ADR 0144): null, or this call's modulation sums by
    // CompParam (0..1 space, mod_params.hpp comp_mod_spec): the parameters
    // are picked up as their effective values, through the same smoothing
    // (Thresh, Ratio, Knee and Makeup ramp, Attack and Release at once).
    // The engine calls it once per 32-frame sub-block while they move.
    // `key_left` / `key_right` (issue #255, the COMP slot effect's KEY):
    // null, or the detector's input instead of the bus, `frames` long; the
    // gain is applied to the bus either way.
    void process(float* left, float* right, std::uint32_t frames, bool has_input, const float* mod = nullptr,
                 const float* key_left = nullptr, const float* key_right = nullptr) noexcept;

    // Audio thread (issue #255: a COMP slot's move crossfade): takes
    // `other`'s settings and state (prepared the same way).
    void copy_state_from(const TrackCompressor& other) noexcept;

    // Audio thread (and tests): processed this block (ON, or fading out).
    [[nodiscard]] bool running() const noexcept { return running_; }
    // Audio thread: the reduction now (dB, >= 0) and the ON fade (0..1).
    [[nodiscard]] float gain_reduction_db() const noexcept { return static_cast<float>(gr_); }
    [[nodiscard]] float wet() const noexcept { return wet_.value; }
    // Audio thread (PANIC HOLD, issue #53): no reduction from here (a jump:
    // called while the bus is silenced).
    void reset_gain() noexcept { gr_ = 0.0; }

    // Audio thread, at the end of a meter window: the window's largest
    // reduction and the reduction now (dB). True if they are to be posted
    // (the window reduced, or the last one posted did and this one does
    // not: one 0 / 0). Starts the next window.
    bool take_meter(float& max_db, float& now_db) noexcept;

private:
    void pick_up() noexcept;
    [[nodiscard]] float effective(std::size_t i) const noexcept; // the base, plus mod_
    [[nodiscard]] float makeup_target() const noexcept;

    std::atomic<bool> on_{false};
    std::atomic<bool> auto_{false};
    std::array<std::atomic<float>, comp_param_count> params_{};

    const float* mod_ = nullptr; // during process(): its sums

    // Audio thread.
    double rate_ = 48000.0;
    std::uint32_t ramp_frames_ = 960;
    bool running_ = false;
    bool seen_auto_ = false;
    std::array<float, comp_param_count> seen_{};
    FxRamp threshold_; // dB
    FxRamp slope_;     // 1 - 1 / ratio
    FxRamp knee_;      // dB
    FxRamp makeup_;    // dB, the applied makeup (AUTO's or the knob's)
    FxRamp wet_;       // ON / OFF: 0 .. 1
    double attack_coef_ = 0.0; // per frame (double: a 2 s release at 96 kHz is 1 - 5e-6)
    double release_coef_ = 0.0;
    double gr_ = 0.0;     // dB
    double gr_max_ = 0.0; // this meter window
    bool posted_gr_ = false;
};

} // namespace pun::engine
