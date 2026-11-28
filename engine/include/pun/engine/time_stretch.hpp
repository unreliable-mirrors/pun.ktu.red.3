// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Time-stretch (ADR 0209, issue #187): a sound made longer or shorter
// without changing its pitch. Our own stretcher, no library. Offline: a
// whole sample at once, off the audio thread, like the pitch cache's
// renders (0027, 0030); the background render that uses it is #188.
//
// The input is a time map: source frame -> output frame, piecewise linear
// (a constant ratio is a map of two points; warp, #190, gives one point per
// marker). The output has exactly the map's last output frame, rounded, as
// its length.
//
// The method (as built: ADR 0213, chosen by measurement against WSOLA):
// - A phase vocoder with a fixed output hop. Each output frame reads the
//   source where the map puts it. The phase advance of every bin is
//   measured over exactly one output hop (a second analysis frame one hop
//   earlier), so no frequency is estimated or unwrapped: tones keep their
//   pitch at any ratio.
// - Identity phase locking: the bins around each spectral peak turn with
//   the peak (Laroche & Dolson), so partials don't smear into phasiness.
// - One rotation per bin for all channels, from the channels' summed
//   phase advance: the phase and level differences between L and R are
//   those of the source, so the stereo image is kept (and L = -R stays so).
// - Transients: detected onsets (and frame 0, the attack) get a short 1:1
//   stretch of the map around them, and the phases are reset to the
//   source's as the onset enters the window. Every frame that sees the
//   onset is then an exact copy of the source there: hits stay sharp, with
//   no flam or smear. The map is stretched a little more between onsets so
//   every map point (marker) still lands where it says.
// - WSOLA (waveform-similarity overlap-add, the same transient handling)
//   is kept as a selectable method for comparison.
//
// Threads: everything here runs off the audio thread (it allocates).
// StretchRender::cancel() and progress() may be called from any thread.
// Deterministic: the same input and settings give the same output, bit
// for bit.

#include <pun/engine/sample.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace pun::engine {

struct TimeMapPoint {
    double source = 0.0; // a source frame
    double output = 0.0; // where it lands in the output
};

// A piecewise-linear, strictly increasing map from source frames to output
// frames. Starts at (0, 0) and ends at (source frames, output frames).
class TimeMap {
public:
    // `points`: at least two, strictly increasing in both, the first (0, 0),
    // the last at least one output frame. Throws std::invalid_argument
    // otherwise.
    explicit TimeMap(std::vector<TimeMapPoint> points);

    // The whole source at one ratio (output length / source length): the
    // output is round(source_frames * ratio) frames (at least 1).
    [[nodiscard]] static TimeMap uniform(std::int64_t source_frames, double ratio);
    // The whole source stretched to exactly `output_frames`.
    [[nodiscard]] static TimeMap to_length(std::int64_t source_frames, std::int64_t output_frames);

    [[nodiscard]] const std::vector<TimeMapPoint>& points() const noexcept { return points_; }
    [[nodiscard]] double source_end() const noexcept { return points_.back().source; }
    [[nodiscard]] double output_end() const noexcept { return points_.back().output; }
    // The output's length in frames: output_end(), rounded.
    [[nodiscard]] std::int64_t output_frames() const noexcept;

    // The map and its inverse; outside the map they continue at slope 1.
    [[nodiscard]] double output_at(double source) const noexcept;
    [[nodiscard]] double source_at(double output) const noexcept;

private:
    std::vector<TimeMapPoint> points_;
};

enum class StretchMethod : std::uint8_t {
    phase_vocoder, // the default (see above)
    wsola,         // for comparison
};

struct StretchSettings {
    StretchMethod method = StretchMethod::phase_vocoder;
    // Phase vocoder: the FFT window at 48 kHz (a power of two, scaled with
    // the rate to the nearest power of two) and windows per output hop.
    std::uint32_t window_frames_48k = 4096;
    std::uint32_t overlap = 8;
    // WSOLA: the window at 48 kHz (50 % overlap) and how far either side of
    // the map's position it may look for the best-matching segment.
    std::uint32_t wsola_window_frames_48k = 1536;
    std::uint32_t wsola_search_frames_48k = 384;
    // Keep transients sharp (above). Off: the map is followed as is.
    bool keep_transients = true;
    // Onset detection: higher finds fewer onsets.
    double transient_sensitivity = 1.0;
    // Output hops between checks of `cancelled` and progress reports.
    std::uint32_t chunk_hops = 32;
};

// The onsets the stretcher keeps sharp, in source frames, ascending (frame
// 0 is not listed). For tests and diagnostics.
[[nodiscard]] std::vector<std::int64_t> detect_stretch_transients(const Sample& source,
                                                                  const StretchSettings& settings = {});

// Off the audio thread. Returns `source` stretched along `map` (whose
// source end should be source.frames(); the source is read as silence
// past its end), with the source's rate and channels and exactly
// map.output_frames() frames. Returns nullptr if `cancelled` (checked every
// chunk) returns true. `progress` (optional) gets the fraction done, from 0
// to 1, on the calling thread.
[[nodiscard]] std::shared_ptr<const Sample> render_time_stretched(
    const Sample& source, const TimeMap& map, const StretchSettings& settings = {},
    const std::function<bool()>& cancelled = {}, const std::function<void(double)>& progress = {});

// A render job with cancel and progress for another thread to watch.
class StretchRender {
public:
    StretchRender(std::shared_ptr<const Sample> source, TimeMap map, StretchSettings settings = {});

    StretchRender(const StretchRender&) = delete;
    StretchRender& operator=(const StretchRender&) = delete;

    // The caller's thread: renders and returns the stretched copy, or
    // nullptr if cancelled (before or during the run).
    [[nodiscard]] std::shared_ptr<const Sample> run();

    // Any thread.
    void cancel() noexcept { cancel_.store(true, std::memory_order_relaxed); }
    [[nodiscard]] bool cancelled() const noexcept { return cancel_.load(std::memory_order_relaxed); }
    // Any thread: 0 to 1; only grows; 1 once run() has finished a render.
    [[nodiscard]] double progress() const noexcept { return progress_.load(std::memory_order_relaxed); }

    [[nodiscard]] const TimeMap& map() const noexcept { return map_; }

private:
    std::shared_ptr<const Sample> source_;
    TimeMap map_;
    StretchSettings settings_;
    std::atomic<bool> cancel_{false};
    std::atomic<double> progress_{0.0};
};

} // namespace pun::engine
