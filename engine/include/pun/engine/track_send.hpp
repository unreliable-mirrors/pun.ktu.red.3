// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Sends A and B of a track (issue #48; ADR 0060, 0066): two fixed sends per
// track, A (to the DELAY return) and B (to the REVERB return), each tapping
// the track's bus PRE or POST (the default) and adding into its return bus.
//
// Where they tap (track_channel.hpp has the whole flow):
//
//   bus t ─ TRACK FX ─ compressor ─┬─> PRE taps: stereo, before Level / Pan
//                                  ▼
//                     Level × Pan × MUTE (the channel)
//                                  ├─> POST taps: stereo, after Level, Pan
//                                  ▼    and MUTE (what the track adds to MAIN)
//                                MAIN
//
//   return bus A / B (stereo, preallocated) ─ [its effect, in place: later]
//     ─ Return level ─> MAIN, after the tracks, before the master gain.
//
// Amount: in dB, -inf to +6 dB (a gain of 0 to 1.995; 0 dB is exactly 1),
// the same scale as a track's Level. -inf (the default) is off: the send is
// not run at all once its gain has ramped to 0, so 16 tracks with their
// sends off cost a few compares per block.
//
// MUTE cuts both sends, PRE included (ADR 0060): a POST send taps the
// channel after MUTE, so it is cut with the channel's own fade; begin_block()
// takes the channel's MUTE and ramps the PRE gains to 0 while it is set,
// back to their amounts when it clears. Its `held` flag (CUE's "sends
// held", ADR 0053 / issue #52) ramps every send to 0, PRE and POST, since a
// cued track's channel still sounds (into CUE).
//
// Smoothing: every gain ramps linearly over the channel's smoothing time
// (EngineConfig::channel_smoothing_ms), frame by frame, from the target
// back so it lands exactly. Each send has one gain per tap: the tap it is
// not on is at 0, so a PRE / POST switch crossfades the two taps over the
// ramp instead of jumping. Parameters are atomics, read once per block
// (begin_block); under modulation (ADR 0064, 0135) the Engine passes the
// effective amounts to begin_block once per 32-frame sub-block (issue #108).

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace pun::engine {

inline constexpr std::size_t send_count = 2; // A (DELAY), B (REVERB)
inline constexpr std::size_t return_count = send_count;
inline constexpr float send_max_db = 6.0f;

enum class SendTap : std::uint8_t {
    post = 0, // after Level, Pan and MUTE (the default)
    pre = 1,  // after the track compressor, before Level and Pan
};

// One linear gain ramp: lands exactly on its target after `frames` frames.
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

struct TrackSendsStatus {
    std::array<float, send_count> amount_db{}; // -inf when off
    std::array<SendTap, send_count> tap{};
};

class TrackSends {
public:
    TrackSends() noexcept;

    // Any thread. Amount in dB (-inf allowed; clamped to +6); NaN or a send
    // out of range is refused (false).
    bool set_amount_db(std::size_t send, float db) noexcept;
    bool set_tap(std::size_t send, SendTap tap) noexcept;
    [[nodiscard]] float amount_db(std::size_t send) const noexcept;
    [[nodiscard]] SendTap tap(std::size_t send) const noexcept;
    // The amount in 0..1 (mod_params.hpp: send_amount_spec), stored by
    // set_amount_db (issue #108): what modulation adds to. 0 out of range.
    [[nodiscard]] float amount_unit(std::size_t send) const noexcept;
    [[nodiscard]] TrackSendsStatus status() const noexcept;

    // Audio thread (or the control thread, not while rendering): jumps to
    // the parameters' gains, not cut. `ramp_frames`: the smoothing time in
    // frames (>= 1).
    void prepare(std::uint32_t ramp_frames) noexcept;

    // Audio thread, once per block: picks up changed parameters, `mute`
    // (cuts the PRE sends; POST is cut by the channel) and `held` (cuts
    // both; CUE, issue #52) and starts ramps to their gains. `at_once`
    // jumps to them instead (a cued track as the cue pair turns live,
    // issue #73).
    // `effective_db`, when given: the amounts to use in place of the parameters
    // (send_count values; the effective ones under modulation, issue #108,
    // once per 32-frame sub-block).
    void begin_block(bool mute, bool held = false, bool at_once = false, const float* effective_db = nullptr) noexcept;

    // Audio thread: any send active at this tap (ramping or not at 0).
    [[nodiscard]] bool active(SendTap tap) const noexcept;

    // Audio thread: for every send active at `tap`, return s += source ×
    // its gain (`return_left[s]`, `return_right[s]`), for `frames` frames;
    // the ramps at this tap move on. Returns a bit per return written
    // (bit s: return s).
    unsigned process(SendTap tap, const float* left, const float* right, float* const* return_left,
                     float* const* return_right, std::uint32_t frames) noexcept;
    // Audio thread: `frames` frames with nothing sent at `tap` (a silent bus,
    // or a tap with nothing active): its ramps move on.
    void skip(SendTap tap, std::uint32_t frames) noexcept;
    void skip(std::uint32_t frames) noexcept
    {
        skip(SendTap::pre, frames);
        skip(SendTap::post, frames);
    }

    // Audio thread (tests): the gain of `send` at `tap` now.
    [[nodiscard]] float gain(std::size_t send, SendTap tap) const noexcept;

private:
    [[nodiscard]] float target(std::size_t send, SendTap tap) const noexcept;

    std::array<std::atomic<float>, send_count> amount_db_;
    std::array<std::atomic<std::uint8_t>, send_count> tap_;
    std::array<std::atomic<float>, send_count> amount_unit_;

    // Audio thread.
    std::array<float, send_count> seen_db_{};
    std::array<SendTap, send_count> seen_tap_{};
    bool seen_mute_ = false;
    bool seen_held_ = false;
    GainRamp ramp_[send_count][2]{}; // [send][tap]
    std::uint32_t ramp_frames_ = 1;
};

} // namespace pun::engine
