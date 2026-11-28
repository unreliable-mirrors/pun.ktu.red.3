// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// EXPORT's sample-rate conversion (issue #159, ADR 0182): the mix and the
// stems are rendered at the set's rate and converted at the end when the
// export asks for another one (44.1, 48 or 96 kHz).
//
// A Kaiser-windowed sinc, offline quality (not the voices' 64-tap kernel,
// engine/resampler.hpp, whose cutoff sits at Nyquist):
//   - exact rational ratio: the rates are whole numbers of Hz, so output
//     frame n sits at input position n * from / to, phase (n * M) mod L with
//     M / L the reduced ratio. Up to `max_table_phases` phases are
//     tabulated (every 44.1 / 48 / 88.2 / 96 / 192 kHz pair is, at most 320);
//     past that each frame's taps are computed on the fly (slow, exact).
//   - passband flat to 0.45 x the lower rate (19.8 kHz at 44.1 kHz), the
//     stopband from 0.5 x the lower rate (its Nyquist), so nothing above the
//     output's Nyquist folds back: alias rejection and stopband `stop_db`;
//   - 160 taps at the lower rate (`half_taps` each side), stretched by the
//     ratio when going down (96 -> 44.1 kHz: 350 input taps);
//   - each phase's taps sum to 1 (DC passes exactly);
//   - centred: no delay. The output holds output_frames(in) frames: the
//     input's length at the new rate, rounded up; the input is taken as
//     silent before its start and after its end.
//
// Streaming: push() any number of frames, finish() once; the converted
// frames are appended to the caller's vectors (one per channel). Not
// real-time safe (allocates); the export's worker thread runs it.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace pun::platform {

class ExportResampler {
public:
    static constexpr double passband = 0.45; // x the lower rate
    static constexpr double stopband = 0.50; // x the lower rate
    static constexpr double stop_db = 120.0; // the Kaiser window's design attenuation
    static constexpr int half_taps = 80;     // at the lower rate, each side
    static constexpr std::int64_t max_table_phases = 4096;

    // Rates in Hz, rounded to whole numbers; both > 0. Channels >= 1.
    ExportResampler(double from_rate, double to_rate, std::size_t channels);

    // Planar input: `in[c]` holds `frames` frames of channel c.
    void push(const float* const* in, std::size_t frames, std::vector<std::vector<float>>& out);
    // The rest, up to output_frames(total pushed). Call once; push() after
    // it does nothing.
    void finish(std::vector<std::vector<float>>& out);

    [[nodiscard]] static std::int64_t output_frames(std::int64_t in_frames, double from_rate, double to_rate);
    [[nodiscard]] std::size_t channels() const noexcept { return buf_.size(); }
    // Taps per output frame, in input frames.
    [[nodiscard]] int taps() const noexcept { return 2 * half_; }

private:
    void produce(std::vector<std::vector<float>>& out);
    void compute_taps(std::int64_t phase, float* taps) const;
    void compact();

    std::int64_t from_ = 0, to_ = 0; // Hz
    std::int64_t m_ = 1, l_ = 1;     // reduced: input step M, output step L
    int half_ = half_taps;           // input frames each side
    double fc_ = 0.0;                // cutoff, cycles per input frame
    double beta_ = 0.0;
    std::vector<float> table_;       // l_ phases x taps(), when tabulated
    std::vector<float> scratch_;     // one frame's taps, when not
    std::vector<std::vector<float>> buf_;
    std::int64_t base_ = 0;          // input index of buf_[c][0]
    std::int64_t in_count_ = 0;      // frames pushed
    std::int64_t out_count_ = 0;     // frames produced
    std::int64_t pos_ = 0;           // floor(out_count_ * M / L)
    std::int64_t phase_ = 0;         // (out_count_ * M) mod L
    bool finished_ = false;
};

} // namespace pun::platform
