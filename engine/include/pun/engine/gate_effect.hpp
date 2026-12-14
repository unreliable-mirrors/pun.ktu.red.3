// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// GATE (issue #335, ADR 0368, as built 0383): a noise gate as a TRACK FX
// slot effect, EffectType::gate. While the key is loud the slot's input
// passes as it is; HOLD after the key falls quiet it closes, down to RANGE.
//
// Parameters (EffectParams indices; the slot's Mix is the chain's, default 1):
//   0 threshold  -80..0 dBFS (default -30): where it opens
//   1 attack     0.1..50 ms (default 0.5): from closed to open
//   2 hold       0..500 ms (default 120)
//   3 release    5..2000 ms (default 60): from open to closed
//   4 range      -80..0 dB (default -80): the gain while closed; 0 never closes
//   5 (unused)
//   6 key        the KEY, a choice (fx_key_*, effect.hpp): 0 SELF, 1..16 the
//                track number (T1..T16), as COMP's, and 17 DRY (default): the
//                track's own signal before its TRACK FX. Rounded and clamped.
//                Not modulatable.
//   7 key_hpf    Hz, 20 (OFF, default) .. 500, log: COMP's KEY HPF
//                (key_high_pass.hpp), on the key only
// KEY and KEY HPF have COMP's indices. Out-of-range values are clamped, NaN
// keeps the value. THRESHOLD, HOLD and RANGE modulate linearly, ATTACK,
// RELEASE and KEY HPF log.
//
// Gated reverb: a REVERB in one slot, a GATE at its defaults in the next.
// KEY DRY opens it with the hit itself, not with the reverb's tail; HOLD and
// RELEASE set where the tail is cut. In a track's first slot DRY is SELF.
//
// The detector: peak, stereo-linked, per frame: max(|L|, |R|) of the key.
//   - It opens on the first frame at or above THRESHOLD.
//   - Hysteresis: open, it stays open while the key's peaks reach THRESHOLD
//     - hysteresis_db (4 dB), so a key hovering at THRESHOLD doesn't chatter.
//   - The key counts as quiet once no peak has reached that for
//     detector_ms (10 ms: half a cycle of 50 Hz, so the zero crossings of a
//     low note don't close it). HOLD starts there; then it releases. So it
//     starts to close detector_ms + HOLD after the last loud peak.
//
// The gain (the same on both sides):
//   - ATTACK: linear in gain, the whole way from RANGE to 1 in the ATTACK
//     time, then exactly 1 (the input bit for bit).
//   - RELEASE: linear in dB, the whole way from 0 dB to RANGE in the RELEASE
//     time, then exactly RANGE.
//   A turn half-way goes on from the gain it has: nothing jumps. A new RANGE
//   is reached over ramp_seconds, or at the RELEASE's pace when lower.
// After reset() it is closed.
//
// No latency, no tail: silence in is silence out. The chain goes on running
// a GATE on a silent bus (fx_chain.hpp), so the key is followed all the time
// and the gate is right when sound comes back.
//
// Meter: the gain reduction as COMP's (take_gr_meter), and gate_open(); the
// engine posts both per slot (MeterEvent::fx_gr, MeterEvent::open).
//
// Real time (ADR 0003): prepare() sizes the key buffer; the rest allocates
// nothing.

#include <pun/engine/effect.hpp>
#include <pun/engine/fx_chain.hpp> // FxRamp
#include <pun/engine/key_high_pass.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace pun::engine {

class GateEffect final : public Effect {
public:
    static constexpr std::size_t threshold = 0;
    static constexpr std::size_t attack = 1;
    static constexpr std::size_t hold = 2;
    static constexpr std::size_t release = 3;
    static constexpr std::size_t range = 4;
    static constexpr std::size_t key = 6;     // CompEffect::key
    static constexpr std::size_t key_hpf = 7; // CompEffect::key_hpf

    static constexpr float min_db = -80.0f; // THRESHOLD and RANGE: -80..0 dB
    static constexpr float min_attack_ms = 0.1f;
    static constexpr float max_attack_ms = 50.0f;
    static constexpr float max_hold_ms = 500.0f;
    static constexpr float min_release_ms = 5.0f;
    static constexpr float max_release_ms = 2000.0f;

    static constexpr float default_threshold_db = -30.0f;
    static constexpr float default_attack_ms = 0.5f;
    static constexpr float default_hold_ms = 120.0f;
    static constexpr float default_release_ms = 60.0f;
    static constexpr float default_range_db = min_db;

    static constexpr float hysteresis_db = 4.0f;
    static constexpr double detector_ms = 10.0;
    static constexpr double ramp_seconds = 0.02; // RANGE

    GateEffect() noexcept;

    void prepare(double sample_rate, std::uint32_t max_block) override;
    void reset() noexcept override;
    void set_params(const EffectParams& params) noexcept override;
    void set_key(const float* left, const float* right) noexcept override;
    [[nodiscard]] int key_in_use() const noexcept override { return key_; }
    void process(float* left, float* right, std::uint32_t frames) noexcept override;
    [[nodiscard]] std::uint32_t tail_frames() const noexcept override { return 0; }
    void copy_state_from(const Effect& other) noexcept override;
    bool take_gr_meter(float& max_db, float& now_db) noexcept override;
    [[nodiscard]] bool gate_open() const noexcept override { return open_; }

    // Tests: the gain now (linear), the KEY HPF in use (0: OFF).
    [[nodiscard]] double gain() const noexcept { return gain_; }
    [[nodiscard]] float hpf_hz() const noexcept { return hpf_.hz(); }

private:
    void run(float* left, float* right, const float* key_l, const float* key_r, std::uint32_t frames) noexcept;

    double rate_ = 48000.0;
    std::uint32_t max_block_ = 0;

    // The settings, for the next process().
    EffectParams seen_;
    float open_at_ = 1.0f;        // linear: it opens at or above this
    float stay_at_ = 1.0f;        // ... and stays open at or above this
    std::uint32_t hold_frames_ = 0; // the detector's time and HOLD
    double up_ = 1.0;             // the gain's step per frame, opening
    double down_ = 0.0;           // ... its factor per frame, closing
    int key_ = fx_key_dry;
    KeyHighPass hpf_;
    FxRamp range_;                // dB

    // State.
    bool primed_ = false; // false after reset: the next set_params jumps to its RANGE
    bool open_ = false;
    std::uint32_t since_ = 0; // open: frames since the last loud peak
    double gain_ = 1.0;
    double gain_min_ = 1.0; // this meter window

    const float* key_left_ = nullptr; // set_key(), for the next process() only
    const float* key_right_ = nullptr;
    std::vector<float> key_buffer_[2]; // the filtered key (max_block each)
};

} // namespace pun::engine
