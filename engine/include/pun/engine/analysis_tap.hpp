// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Spectrum analysis taps (issue #223, ADR 0249, 0261): the engine copies a
// point of the mix, as mono (L + R) / 2, into a ring the UI reads; the FFT
// runs off the audio thread (the app, #224).
//
// The points (Engine::add_analysis_tap):
//   - main: MAIN after the limiter (and the audition on MAIN), before the
//     master fader;
//   - track_pre: a track's bus before its TRACK FX chain (its voices and its
//     monitored input);
//   - track_post: the track after its chain, compressor, Level, Pan, MUTE
//     and SOLO, and the PANIC HOLD fade: what its channel puts out, before
//     the master gain. On MAIN that is its share of MAIN; a cued track's
//     POST is what it sends to CUE (the channel's output, wherever it goes).
//
// AnalysisRing: one writer (the audio thread), one reader (the control
// thread). The writer never waits: a full ring overwrites its oldest frames.
// The reader copies the latest frames and checks afterwards which of them
// the writer may have overwritten meanwhile (a seqlock over the frame
// counter), dropping those: it never returns a torn frame.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace pun::engine {

enum class AnalysisPoint : std::uint8_t {
    main,       // MAIN after the limiter, before the master fader
    track_pre,  // a track's bus before its TRACK FX
    track_post, // a track after its chain, compressor and channel
};

// At most this many taps at once (ADR 0249; the UI uses up to 7, ADR 0255).
inline constexpr std::size_t analysis_tap_capacity = 8;
// Frames each ring holds: 2^14, about 340 ms at 48 kHz (and 170 at 96).
// A reader asks for up to this many; the analysis needs 4096 + a hop.
inline constexpr std::uint32_t analysis_ring_frames = 16384;

// A tap's handle: 0 is none. Unique for the engine's life (a dropped tap's
// id never comes back), so a stale id reads nothing.
struct AnalysisTapId {
    std::uint32_t value = 0;

    [[nodiscard]] constexpr bool valid() const noexcept { return value != 0; }
    friend constexpr bool operator==(AnalysisTapId, AnalysisTapId) noexcept = default;
};

// One read (AnalysisRing::read_latest, Engine::read_analysis_tap).
struct AnalysisRead {
    // Frames copied to the front of the reader's buffer, oldest first: as
    // many as asked for, fewer while the tap is new (or just restarted by
    // Engine::prepare: only frames at the new rate are read), 0 for a tap that is
    // gone or not started yet (its command not yet taken by the audio thread).
    std::uint32_t frames = 0;
    // The tap's running frame count: frames written since it started, the
    // last one copied the frame `end - 1`. A reader whose last read ended at
    // `e` missed `end - frames - e` frames if that is above 0 (the ring
    // overran: its oldest went).
    std::uint64_t end = 0;
    double sample_rate = 0.0; // of the frames read (0 for a tap that is gone or not started)
};

class AnalysisRing {
public:
    // Control thread: allocates `frames` (a power of two, at least 2) frames.
    explicit AnalysisRing(std::uint32_t frames = analysis_ring_frames);

    AnalysisRing(const AnalysisRing&) = delete;
    AnalysisRing& operator=(const AnalysisRing&) = delete;

    // Writer (the audio thread, or the control thread while nothing renders).
    // start: the frames written from here on are tap `id`'s (its count
    // starts at 0), at `sample_rate`. restart: the same tap goes on at
    // `sample_rate` (Engine::prepare): its count runs on, and the frames
    // before are no longer read (another rate, or from before a gap).
    // stop: no tap's.
    void start(std::uint32_t id, double sample_rate) noexcept;
    void restart(double sample_rate) noexcept;
    void stop() noexcept;
    // Appends (left[i] + right[i]) / 2; right nullptr: left alone.
    void write(const float* left, const float* right, std::uint32_t frames) noexcept;

    // Reader (one thread): the latest min(out.size(), capacity) frames of
    // tap `id`, into the front of `out`. Never waits.
    [[nodiscard]] AnalysisRead read_latest(std::uint32_t id, std::span<float> out) const noexcept;

    [[nodiscard]] std::uint32_t capacity() const noexcept { return mask_ + 1; }
    [[nodiscard]] std::uint32_t id() const noexcept { return id_.load(std::memory_order_acquire); }

private:
    std::uint32_t mask_;
    std::unique_ptr<std::atomic<float>[]> data_;
    // Frames written over the ring's life (never reset), and the count the
    // writer is filling up to (ahead of written_ during a write).
    std::atomic<std::uint64_t> written_{0};
    std::atomic<std::uint64_t> writing_{0};
    std::atomic<std::uint64_t> start_{0}; // written_ when the current tap started (its count's 0)
    std::atomic<std::uint64_t> from_{0};  // its first frame to read (start_, or the last restart)
    std::atomic<double> rate_{0.0};
    std::atomic<std::uint32_t> id_{0};

    static_assert(std::atomic<float>::is_always_lock_free);
    static_assert(std::atomic<double>::is_always_lock_free);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
};

} // namespace pun::engine
