// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The channel end of a track (issue #41; ADR 0060, 0066): Level, Pan and
// MUTE, applied to the track's bus on its way into MAIN, and the meter of
// what it sends there.
//
// Signal flow per engine block (Engine::render_block):
//
//   voices of track t ─┐
//   monitored input  ──┴─> bus t (stereo, preallocated, pre-fader)
//                            │   the TRACK FX chain, in place on the bus
//                            │   (issue #42; fx_chain.hpp)
//                            │   the track compressor, in place, when ON
//                            │   (issue #47; track_compressor.hpp)
//                            ▼
//                     Level × Pan × MUTE × SOLO cut (smoothed per frame)
//                            ├─> CUE (issue #52; CueRoute below): a
//                            │   cued track goes to the CUE bus instead
//                            │   of MAIN (crossfaded)
//                            ▼
//                     MAIN += bus t, in track order
//                            ▼
//                     master gain ──> out
//
// Parameters: any thread sets them (atomics); the audio thread reads them
// once per block (begin_block), turns them into a per-side gain and ramps
// to it linearly over the smoothing time, frame by frame, so a move never
// zips and MUTE never clicks. Modulation (ADR 0064, 0135) adds to them:
// with a modulator on the channel, the Engine calls begin_block(level_db,
// pan) once per 32-frame sub-block with the effective values (issue #108).
//
// Level: -inf to +6 dB (a gain of 0 to 1.995). 0 dB is a gain of exactly 1.
// Pan: -1 (left) to +1 (right), equal-power (sin / cos) normalised so the
// centre is unity on each side: left = sqrt(2) cos(theta), right =
// sqrt(2) sin(theta), theta = (pan + 1) pi / 4. The power sum is the same
// at every position (left^2 + right^2 = 2), the centre is exactly 1 / 1
// (bit-identical to no pan), and a hard pan is +3.01 dB on its side and
// silence on the other: the centre is 3 dB below a hard pan, the -3 dB
// law. On a stereo bus it scales each side (a balance with that curve).
//
// So a track at 0 dB, centred, not muted multiplies by exactly 1 and MAIN
// is the buses' sum.

#include <atomic>
#include <cstdint>

namespace pun::engine {

struct PanGains {
    float left = 1.0f;
    float right = 1.0f;
};

// The pan law above. Pan is clamped to [-1, 1]; 0 gives exactly 1 / 1.
[[nodiscard]] PanGains pan_gains(float pan) noexcept;

inline constexpr float track_level_max_db = 6.0f;

// Level in dB to a gain: -inf (or NaN) is 0, above +6 dB is clamped to +6 dB,
// 0 dB is exactly 1.
[[nodiscard]] float level_gain(float db) noexcept;

// A stereo peak meter: the largest absolute sample per side since the last
// take(). Audio thread.
struct PeakMeter {
    float left = 0.0f;
    float right = 0.0f;
    bool posted_sound = false; // the last value posted was not silence

    void add(const float* l, const float* r, std::uint32_t frames) noexcept;
    void reset() noexcept { *this = {}; }
};

// One linear gain ramp: lands exactly on its target after `frames` frames
// (PANIC HOLD's fade; the sends' until ADR 0245). Audio thread.
struct GainRamp {
    float gain = 0.0f;
    float target = 0.0f;
    float step = 0.0f;
    std::uint32_t left = 0; // frames still to ramp

    // Ramp from where the gain is now to `to` over `frames` (>= 1) frames.
    void start(float to, std::uint32_t frames) noexcept;
    void jump(float to) noexcept { gain = target = to, step = 0.0f, left = 0; }
    // Something to do: ramping, or settled at a gain other than 0.
    [[nodiscard]] bool active() const noexcept { return left > 0 || gain != 0.0f; }
    void skip(std::uint32_t frames) noexcept;
};

class TrackChannel {
public:
    // Any thread. Level in dB (-inf allowed; clamped to +6), pan in [-1, 1]
    // (clamped), mute. NaN is ignored (returns false).
    bool set_level_db(float db) noexcept;
    bool set_pan(float pan) noexcept;
    void set_mute(bool on) noexcept { mute_.store(on, std::memory_order_relaxed); }
    [[nodiscard]] float level_db() const noexcept { return level_db_.load(std::memory_order_relaxed); }
    [[nodiscard]] float pan() const noexcept { return pan_.load(std::memory_order_relaxed); }
    [[nodiscard]] bool muted() const noexcept { return mute_.load(std::memory_order_relaxed); }
    // SOLO (issue #176, ADR 0203): the track's own flag; the Engine keeps
    // the count of soloed tracks. Returns the flag as it was before.
    bool exchange_solo(bool on) noexcept { return solo_.exchange(on, std::memory_order_relaxed); }
    [[nodiscard]] bool soloed() const noexcept { return solo_.load(std::memory_order_relaxed); }
    // Audio thread, before begin_block() / prepare(): silenced by another
    // track's solo (some track soloed, not this one, and it is not cued).
    // It fades like MUTE (cut()).
    void set_solo_cut(bool on) noexcept { solo_cut_ = on; }
    // The bases in 0..1 (mod_params.hpp: channel_level_spec, channel_pan_spec),
    // stored by the setters (issue #108): what modulation adds to.
    [[nodiscard]] float level_unit() const noexcept { return level_unit_.load(std::memory_order_relaxed); }
    [[nodiscard]] float pan_unit() const noexcept { return pan_unit_.load(std::memory_order_relaxed); }

    // Audio thread (or the control thread, not while rendering): jumps to
    // the parameters' gains (no ramp) and clears the meter. `ramp_frames`:
    // the smoothing time in frames (>= 1).
    void prepare(std::uint32_t ramp_frames) noexcept { prepare(ramp_frames, level_db(), pan()); }
    // The same, settled at this level and pan in place of the parameters
    // (the master fader: the master level's cut alone, ADR 0376).
    void prepare(std::uint32_t ramp_frames, float level_db, float pan) noexcept;

    // Audio thread, once per block: picks up changed parameters and starts
    // a ramp to their gains from where the gains are now.
    void begin_block() noexcept { begin_block(level_db(), pan()); }
    // The same with this level and pan in place of the parameters: the
    // effective values under modulation (issue #108), once per 32-frame
    // sub-block, through the same smoothing. MUTE is the parameter.
    void begin_block(float level_db, float pan) noexcept;

    // Audio thread: main += bus × gain for `frames` frames (the ramp moves
    // on), metering what it adds. A settled gain of 1 adds the bus as it
    // is; a settled gain of 0 (muted, -inf) adds nothing.
    void mix_into(const float* bus_left, const float* bus_right, float* main_left, float* main_right,
                  std::uint32_t frames) noexcept;
    // Audio thread: bus × gain in place, for `frames` frames (the ramp moves
    // on), metering the result: the same samples mix_into() would add, for
    // the EXPORT stems to tap (issue #158). The caller adds the bus into
    // MAIN.
    void apply(float* bus_left, float* bus_right, std::uint32_t frames) noexcept;
    // Audio thread: `frames` frames of silence on the bus (the ramp moves on).
    void skip(std::uint32_t frames) noexcept;
    // Audio thread: MUTE (or the solo cut) as picked up by the last
    // begin_block() (issue #176).
    [[nodiscard]] bool cut() const noexcept { return seen_mute_ || seen_solo_cut_; }

    // Audio thread: the per-side gain now (after the last mix_into / skip).
    [[nodiscard]] PanGains gains() const noexcept { return {gain_[0], gain_[1]}; }
    [[nodiscard]] bool ramping() const noexcept { return ramp_left_ > 0; }
    // Audio thread: settled at a gain of 0 on both sides (muted, or -inf):
    // the channel adds nothing.
    [[nodiscard]] bool silent() const noexcept { return ramp_left_ == 0 && gain_[0] == 0.0f && gain_[1] == 0.0f; }

    PeakMeter meter; // audio thread: the channel's output (post-fader)

private:
    [[nodiscard]] PanGains target_gains() const noexcept;

    std::atomic<float> level_db_{0.0f};
    std::atomic<float> pan_{0.0f};
    std::atomic<bool> mute_{false};
    std::atomic<bool> solo_{false};
    std::atomic<float> level_unit_{60.0f / 66.0f}; // 0 dB
    std::atomic<float> pan_unit_{0.5f};            // centre

    // Audio thread.
    float seen_db_ = 0.0f;
    float seen_pan_ = 0.0f;
    bool seen_mute_ = false;
    bool solo_cut_ = false;
    bool seen_solo_cut_ = false;
    float gain_[2] = {1.0f, 1.0f};
    float target_[2] = {1.0f, 1.0f};
    float step_[2] = {0.0f, 0.0f};
    std::uint32_t ramp_left_ = 0;
    std::uint32_t ramp_frames_ = 1;
};

// CUE (issue #52, ADR 0053, 0066): where a track's channel output goes, as
// a gain g from 0 (MAIN) to 1 (CUE): MAIN gets the output x (1 - g), CUE
// x g. A change ramps linearly over the channel's smoothing time, frame by
// frame, so a track moves between the two without a click. Audio thread.
class CueRoute {
public:
    // Jumps to MAIN (false) or CUE (true). `ramp_frames` >= 1.
    void prepare(std::uint32_t ramp_frames, bool to_cue) noexcept;
    // Once per block: a new target starts a ramp from where the gain is;
    // `at_once` jumps to it instead (the cue pair turning live, issue #73).
    void begin_block(bool to_cue, bool at_once = false) noexcept;
    // Settled on MAIN: the channel adds to MAIN as it is (bit-identical).
    [[nodiscard]] bool on_main() const noexcept { return ramp_left_ == 0 && gain_ == 0.0f; }
    [[nodiscard]] float gain() const noexcept { return gain_; }
    // `frames` frames of silence (the ramp moves on).
    void skip(std::uint32_t frames) noexcept;
    // main += in x (1 - g), cue += in x g, for `frames` frames.
    void split(const float* in_left, const float* in_right, float* main_left, float* main_right, float* cue_left,
               float* cue_right, std::uint32_t frames) noexcept;

private:
    float gain_ = 0.0f;
    float target_ = 0.0f;
    float step_ = 0.0f;
    std::uint32_t ramp_left_ = 0;
    std::uint32_t ramp_frames_ = 1;
};

} // namespace pun::engine
