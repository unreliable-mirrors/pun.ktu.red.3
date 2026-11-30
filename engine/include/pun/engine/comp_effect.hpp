// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// COMP (issue #255, ADR 0300): the channel COMP's compressor (ADR 0067,
// 0088; TrackCompressor, track_compressor.hpp) as a TRACK FX slot effect,
// EffectType::comp. The DSP is the channel's own: peak detection,
// feed-forward, stereo-linked, the soft-knee static curve, the reduction
// smoothed in dB by the attack / release one-pole; Thresh, Ratio, Knee and
// Makeup ramp over 20 ms. The effect holds one TrackCompressor, always ON,
// AUTO makeup off.
//
// Parameters (EffectParams indices; the slot's Mix is the chain's, default
// 1: below 1 it is parallel compression, the dry being the slot's input):
//   0 thresh   -60..0 dBFS (default -18)
//   1 ratio    1..20 :1 (default 4)
//   2 attack   0.1..100 ms (default 10)
//   3 release  5..2000 ms (default 120)
//   4 makeup   0..24 dB (default 0)
//   5 knee     0..24 dB (default 6)
//   6 key      the KEY, a choice: 0 SELF (default), 1..16 the track number
//              (T1..T16, the track index + 1); rounded and clamped. Not
//              modulatable.
//   7 key_hpf  Hz, 20 (OFF, default) .. 500, log: a 12 dB / octave
//              Butterworth high-pass on the key only (the detector), so lows
//              don't pump the compressor. As EQ's low cut, the range's bottom
//              is OFF.
// 0..5 are CompParam's indices and modulate with the channel COMP's specs
// (comp_mod_spec); KEY HPF modulates log over 20..500 Hz. NaN keeps the
// value.
//
// The key (the detector's input): the slot's own input (SELF), or a key
// buffer handed in with set_key() before a process() call (issue #256: a
// track's audio after its TRACK FX chain; until then the chain never hands
// one in, so every KEY acts as SELF). The gain is always applied to the
// slot's input. KEY HPF filters whichever key is in use, into a buffer of
// the effect's own (made in prepare()).
//
// No latency, no dry path. Silence in is silence out, but the reduction
// releases with the input gone: tail_frames() is endless while the
// reduction is above comp_gr_meter_floor_db (so the chain keeps it running
// and the GR meter falls back to 0), 0 after.
//
// The GR meter (ADR 0300, as the channel COMP's, issue #47): take_gr_meter()
// gives the meter window's largest reduction and the reduction now, in dB;
// the engine posts it per slot (MeterEvent::fx_gr_base + slot).
//
// Real time (ADR 0003): prepare() sizes the key buffer; the rest allocates
// nothing.

#include <pun/engine/effect.hpp>
#include <pun/engine/track_compressor.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace pun::engine {

class CompEffect final : public Effect {
public:
    static constexpr std::size_t thresh = 0;  // CompParam::threshold
    static constexpr std::size_t ratio = 1;   // CompParam::ratio
    static constexpr std::size_t attack = 2;  // CompParam::attack
    static constexpr std::size_t release = 3; // CompParam::release
    static constexpr std::size_t makeup = 4;  // CompParam::makeup
    static constexpr std::size_t knee = 5;    // CompParam::knee
    static constexpr std::size_t key = 6;
    static constexpr std::size_t key_hpf = 7;

    static constexpr float default_release_ms = 120.0f; // ADR 0300 (the channel COMP's is 100)
    static constexpr int key_self = 0;
    static constexpr int max_key_track = 16;   // T1..T16
    static constexpr float hpf_off_hz = 20.0f; // KEY HPF's bottom: OFF
    static constexpr float max_hpf_hz = 500.0f;
    static constexpr double ramp_seconds = 0.02; // Thresh, Ratio, Knee, Makeup (the channel's smoothing)

    // The KEY of `params`: 0 SELF, or the track number 1..16.
    [[nodiscard]] static int key_track(const EffectParams& params) noexcept;
    // Whether a key_hpf value is ON (above the OFF at 20 Hz).
    [[nodiscard]] static bool hpf_on(float value) noexcept { return value > hpf_off_hz; }

    CompEffect() noexcept;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override;
    void set_params(const EffectParams& params) noexcept override;
    void set_key(const float* left, const float* right) noexcept override;
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override;
    void copy_state_from(const Effect& other) noexcept override;
    bool take_gr_meter(float& max_db, float& now_db) noexcept override;

    // Tests: the reduction now (dB), the KEY in use, the KEY HPF in use
    // (0: OFF).
    [[nodiscard]] float gain_reduction_db() const noexcept { return comp_.gain_reduction_db(); }
    [[nodiscard]] int key_in_use() const noexcept { return key_; }
    [[nodiscard]] float hpf_hz() const noexcept { return hpf_ ? hpf_hz_ : 0.0f; }

private:
    double rate_ = 48000.0;
    std::uint32_t max_block_ = 0;
    TrackCompressor comp_;
    bool primed_ = false; // false after reset: the next set_params jumps to its values

    int key_ = key_self;
    bool hpf_ = false;
    float hpf_hz_ = hpf_off_hz;
    // The KEY HPF: a TPT state-variable filter (Butterworth Q), per side.
    double a1_ = 1.0;
    double a2_ = 0.0;
    double a3_ = 0.0;
    double ic_[2][2]{}; // [side][ic1, ic2]

    const float* key_left_ = nullptr; // set_key(), for the next process() only
    const float* key_right_ = nullptr;
    std::vector<float> key_buffer_[2]; // the filtered key (max_block each)

    void set_hpf(float hz) noexcept;
    void filter_key(const float* in, float* out, int side, std::uint32_t frames) noexcept;
};

} // namespace pun::engine
