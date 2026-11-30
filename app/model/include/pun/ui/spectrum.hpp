// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The SPECTRUM's analysis (issue #224, ADR 0249, 0261, 0262): what the engine's
// analysis taps copy (mono frames) turned into a curve to draw, off the audio
// thread. The views (TRACK FX #225, MASTER #226, the EQ picture #228) draw
// from it; the taps themselves are SpectrumTaps (spectrum_taps.hpp).
//
// - FFT of 4096 frames, Hann window (periodic), 50% overlap: an analysis
//   every 2048 new frames (about 23 a second at 48 kHz).
// - A log axis from 20 Hz to 20 kHz, `points` values across it (512 by
//   default; a view of any width reads level_at(x)), on -90..0 dBFS: a
//   full-scale sine reads 0 dB.
// - 1/12-octave smoothing: each point sums the power under a trapezoid
//   1/12 octave wide (at half height, and in equivalent width), flat over
//   its middle half, but never narrower than 4 bins flat (Hann's main
//   lobe): a sine reads its level at every frequency, and pink noise reads
//   flat where 1/12 octave is wider than 4 bins (above about 810 Hz at
//   48 kHz; below that it rises 3 dB/oct, the FFT's resolution).
// - Ballistics on a supplied clock (ms): a point rises at once to a new
//   analysis and falls at 20 dB/s towards it; the peak line holds 1 s after
//   its last rise, then falls at 10 dB/s, never below the level.
//
// Plain code, no JUCE, no new dependency (the FFT is RealFft below). One
// thread (the message thread); feed() allocates only at a new sample rate
// (the kernels), advance() never.

#include <complex>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace pun::ui {

inline constexpr std::size_t spectrum_fft_size = 4096;
inline constexpr std::size_t spectrum_hop = spectrum_fft_size / 2; // 50% overlap
inline constexpr double spectrum_low_hz = 20.0;
inline constexpr double spectrum_high_hz = 20000.0;
inline constexpr float spectrum_floor_db = -90.0f;
inline constexpr float spectrum_top_db = 0.0f;
inline constexpr double spectrum_smoothing_octaves = 1.0 / 12.0;
// The narrowest smoothing, in FFT bins: Hann's main lobe (a sine's power
// lies within +-1.5 bins of it), with half a bin to spare either side.
inline constexpr double spectrum_min_band_bins = 4.0;
inline constexpr float spectrum_fall_db_per_second = 20.0f;
inline constexpr double spectrum_peak_hold_ms = 1000.0;
inline constexpr float spectrum_peak_fall_db_per_second = 10.0f;
inline constexpr double spectrum_updates_per_second = 30.0;
inline constexpr std::size_t spectrum_default_points = 512;

// The log axis: x 0..1 (left to right) <-> 20 Hz..20 kHz. Out of range x
// and hz are not clamped.
[[nodiscard]] double spectrum_hz(double x) noexcept;
[[nodiscard]] double spectrum_x(double hz) noexcept;

// A radix-2 FFT of real input, `size` a power of two (at least 4): a complex
// FFT of size / 2 and a split. Tables built in the constructor; power()
// never allocates.
class RealFft {
public:
    explicit RealFft(std::size_t size);

    [[nodiscard]] std::size_t size() const noexcept { return n_; }
    // |X_k|^2 for k = 0..size/2 (size/2 + 1 values) of the DFT of `in`
    // (size values; unnormalised: a DC of 1 gives X_0 = size).
    void power(std::span<const float> in, std::span<float> out) noexcept;
    // The complex X_k, k = 0..size/2 (tests).
    void transform(std::span<const float> in, std::span<std::complex<float>> out) noexcept;

private:
    void complex_fft() noexcept; // in place on buf_, size n_ / 2

    std::size_t n_;
    std::vector<std::complex<float>> buf_;     // n / 2
    std::vector<std::complex<float>> twiddle_; // n / 4: exp(-2 pi i k / (n / 2))
    std::vector<std::complex<float>> split_;   // n / 2: exp(-2 pi i k / n)
    std::vector<std::uint32_t> bitrev_;        // n / 2
};

class SpectrumAnalyzer {
public:
    explicit SpectrumAnalyzer(std::size_t points = spectrum_default_points);

    // One read of a tap (engine::AnalysisRead): `frames`, oldest first, the
    // last being frame `end - 1` of the tap's running count, at
    // `sample_rate`. Frames already fed are skipped (a reader may read the
    // latest 8192 every time). A gap (the first frame after the last one
    // fed is missing: the ring overran, or the reader was away), a new rate
    // or the first read restart the overlap: the next analysis waits for
    // 4096 new frames. Runs an analysis at every 2048 new frames and folds
    // it into the display at once (rise; the peak line's hold from
    // `now_ms`). Returns the analyses run. Empty frames or a rate of 0 (a
    // tap gone or not started): nothing.
    std::size_t feed(std::span<const float> frames, std::uint64_t end, double sample_rate, double now_ms);
    // The fall to `now_ms` (the first call only sets the clock). True when
    // any level or peak moved, here or in an analysis since the last call.
    bool advance(double now_ms) noexcept;
    // The overlap restarts (the display stays and falls as usual).
    void restart() noexcept;
    // Everything back to the floor and no rate (a tap moved elsewhere).
    void clear() noexcept;

    [[nodiscard]] std::size_t points() const noexcept { return level_.size(); }
    // The drawn curve and the peak line, dB (floor -90; above 0 is kept,
    // a view clips), point i at x = i / (points - 1).
    [[nodiscard]] std::span<const float> levels() const noexcept { return level_; }
    [[nodiscard]] std::span<const float> peaks() const noexcept { return peak_; }
    // The last analysis alone, without ballistics (tests, averaging).
    [[nodiscard]] std::span<const float> latest() const noexcept { return latest_; }
    [[nodiscard]] double point_x(std::size_t i) const noexcept;
    [[nodiscard]] double point_hz(std::size_t i) const noexcept { return spectrum_hz(point_x(i)); }
    // Linear between the two points around x (0..1, clamped).
    [[nodiscard]] float level_at(double x) const noexcept;
    [[nodiscard]] float peak_at(double x) const noexcept;

    [[nodiscard]] double sample_rate() const noexcept { return rate_; }
    // Counters: analyses run, gaps seen, restarts (gaps, rates, first read).
    [[nodiscard]] std::uint64_t analyses() const noexcept { return analyses_; }
    [[nodiscard]] std::uint64_t gaps() const noexcept { return gaps_; }
    [[nodiscard]] std::uint64_t restarts() const noexcept { return restarts_; }
    // The tap's count fed up to (the next frame expected).
    [[nodiscard]] std::uint64_t fed_end() const noexcept { return fed_end_; }

private:
    void set_rate(double rate);
    void analyze(double now_ms) noexcept;

    RealFft fft_;
    std::vector<float> window_;  // periodic Hann
    double window_power_ = 0.0;  // sum of w^2
    std::vector<float> history_; // the last 4096 frames, a ring
    std::size_t write_ = 0;      // history_'s next write (its oldest when full)
    std::size_t due_ = spectrum_fft_size; // frames until the next analysis
    std::vector<float> frame_;  // windowed, the FFT's input
    std::vector<float> power_;  // |X_k|^2, 2049
    // Per point, set with the rate: the smoothing kernel's weights per bin
    // (each the kernel's area over the bin), from bin kernel_first_[i], at
    // weights_[kernel_offset_[i] .. kernel_offset_[i + 1]).
    std::vector<std::uint32_t> kernel_first_;
    std::vector<std::uint32_t> kernel_offset_;
    std::vector<float> weights_;
    std::vector<float> latest_;
    std::vector<float> level_;
    std::vector<float> peak_;
    std::vector<double> hold_until_; // ms: the peak falls after it
    double rate_ = 0.0;
    bool started_ = false;
    std::uint64_t fed_end_ = 0;
    double last_advance_ = -1.0;
    bool moved_ = false; // an analysis raised a level or peak since advance()
    std::uint64_t analyses_ = 0;
    std::uint64_t gaps_ = 0;
    std::uint64_t restarts_ = 0;
};

// The readout under a finger or the mouse (ADR 0249, 0255): the frequency at
// x on the log axis, the level there, and the nearest note with the cents
// to it (A3 = 440 Hz = note 69, C3 = 60, as everywhere in the app).
struct SpectrumReadout {
    double hz = 0.0;
    float db = spectrum_floor_db;
    int note = 0;  // MIDI note (may be above 127: 20 kHz is 135)
    int cents = 0; // -50..+50 from it
    std::string text; // "1.2K HZ · -18 DB · D5 +37 CT"
};
[[nodiscard]] SpectrumReadout spectrum_readout(double x, float db);
[[nodiscard]] SpectrumReadout spectrum_readout(const SpectrumAnalyzer& analyzer, double x);
// The parts: "62 HZ", "440 HZ", "1.2K HZ", "12.5K HZ"; "-18 DB", "0 DB",
// "+3 DB"; "D5 +37 CT", "A3 +0 CT".
[[nodiscard]] std::string spectrum_hz_text(double hz);
[[nodiscard]] std::string spectrum_db_text(float db);
[[nodiscard]] std::string spectrum_note_text(int note, int cents);

} // namespace pun::ui
