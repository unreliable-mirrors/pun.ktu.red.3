// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The always-listening rolling buffer of one track (ADR 0021, 0009; issue
// #13): the last `held` frames of the track's source (30 s by default),
// preallocated, written by the audio thread, readable from any other thread
// without blocking the writer.
//
// Frames are counted from the first frame written: frame f is the f-th
// frame of the source since the buffer was made (a source change or a
// prepare() makes a new, empty buffer). written() is the number of frames
// written so far; start_time() is the engine sample time of frame 0, so
// frame f was rendered at engine sample time start_time() + f.
//
// Storage: planar, `channels` rings of capacity() = held() + max_write
// frames. The writer writes a block's data first and then publishes the new
// written() count (release). The extra max_write frames are the part being
// overwritten by a write in progress, so the last held() frames before
// written() are always intact, even while the audio thread writes.
//
// Reading (#14, the take; tests): read() copies a range of frames and then
// checks, seqlock style, that the writer has not overwritten any of them
// meanwhile: it loads written() before (acquire) and after the copy, and
// succeeds only if the whole range is inside the last held() frames both
// times. A failed read means the range was too old (or not written yet);
// the reader never waits and the writer never notices it.
//
// Lifetime: a ListenBuffer is shared (std::shared_ptr) between the engine's
// track state and whoever reads it; the audio thread uses it through a raw
// pointer and never touches the count (see Engine).

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace pun::engine {

class ListenBuffer {
public:
    // Allocates (and zeroes) the rings: not on the audio thread.
    // `channels` 1 or 2; `held_frames` > 0; `max_write`: the most frames a
    // single write() may write (the engine's max block size).
    ListenBuffer(std::uint32_t channels, std::size_t held_frames, std::uint32_t max_write, double sample_rate);

    ListenBuffer(const ListenBuffer&) = delete;
    ListenBuffer& operator=(const ListenBuffer&) = delete;

    [[nodiscard]] std::uint32_t channels() const noexcept { return channels_; }
    [[nodiscard]] std::size_t held() const noexcept { return held_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::uint32_t max_write() const noexcept { return max_write_; }
    [[nodiscard]] double sample_rate() const noexcept { return sample_rate_; }

    // Writer (audio) thread only. Appends `frames` frames (at most
    // max_write(); more are cut) from data[c][0..frames) for each channel; a
    // null pointer writes silence. `sample_time`: the engine sample time of
    // the first of them (recorded as start_time() on the first write).
    void write(const float* const* data, std::uint32_t frames, std::int64_t sample_time) noexcept;

    // Any thread. Frames written so far (acquire: the data before it is
    // visible).
    [[nodiscard]] std::int64_t written() const noexcept { return written_.load(std::memory_order_acquire); }
    // Any thread. Frames that can be read now: min(written(), held()).
    [[nodiscard]] std::int64_t available() const noexcept;
    // Any thread. Engine sample time of frame 0 (meaningful once written() > 0).
    [[nodiscard]] std::int64_t start_time() const noexcept { return start_time_.load(std::memory_order_acquire); }

    // Any thread but the writer's. Copies frames [from, from + frames) into
    // out[c][0..frames) for c < channels() (a null pointer is skipped).
    // False (out partly written) if any of them is not in the last held()
    // frames, before or after the copy. Never blocks the writer.
    bool read(std::int64_t from, std::size_t frames, float* const* out) const noexcept;

private:
    std::uint32_t channels_;
    std::size_t held_;
    std::uint32_t max_write_;
    std::size_t capacity_;
    double sample_rate_;
    std::unique_ptr<float[]> data_; // channel c at [c * capacity_, (c + 1) * capacity_)
    std::atomic<std::int64_t> written_{0};
    std::atomic<std::int64_t> start_time_{0};
};

} // namespace pun::engine
