// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// MIDI always listening (issue #34, ADR 0056, 0021): per track, the notes
// played on it, kept like the audio listen buffer (ListenBuffer, ADR 0035)
// so what you just played can be kept (+ ADD LAST, ● REC) and the clip view
// can show what was played over the last clip length.
//
// What is recorded: live note on / note off as played, before MIDI FX
// (ADR 0059), on the track the note went to (ADR 0058). Clip notes are not
// recorded (ADR 0063, 0065), nor a note SET ROOT takes (it is not played,
// it sets the root).
//
// Each event keeps its exact engine sample time, pitch and velocity, and
// its song position: the bar grid's beat position at its frame (the grid
// runs whether or not the transport plays, so the position is kept while
// stopped) and, while the transport plays, the transport's beat position.
//
// Storage: a ring of capacity() events (4096 per track by default: dense
// playing at 128 notes a second for 16 s, 8 bars at 120 BPM), preallocated.
// When it is full the oldest event is dropped. The audio thread writes an
// event's fields and then publishes the new written() count (release).
//
// Reading (any thread but the writer's) never blocks the writer: read()
// copies the events and then checks, seqlock style, which of them the
// writer may have overwritten meanwhile, and drops those (the oldest). The
// slots are atomics read and written relaxed, so a torn event is never
// used and there is no data race. The last capacity() - 1 events are
// always readable.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace pun::engine {

// One note on or note off as played.
struct PlayedEvent {
    std::int64_t sample_time = 0; // engine sample time (frames since prepare())
    double beat = 0.0;            // the bar grid's beat position at that frame
    double song_beat = 0.0;       // the transport's beat position there (0 when stopped)
    float velocity = 0.0f;        // 0..1, as played (note off: 0)
    std::uint8_t pitch = 0;
    bool on = false;
    bool playing = false;         // the transport played at that frame
};

// A note on paired with its note off.
struct PlayedNote {
    std::uint8_t pitch = 0;
    float velocity = 0.0f;
    std::int64_t on_time = 0;     // engine sample time
    double on_beat = 0.0;         // grid beat
    double on_song_beat = 0.0;    // transport beat (meaningful if on_playing)
    bool on_playing = false;
    // Note off (meaningless while held: 0).
    std::int64_t off_time = 0;
    double off_beat = 0.0;
    double off_song_beat = 0.0;
    bool off_playing = false;
    bool held = false;            // no note off yet: still held
};

class PlayedNotesBuffer {
public:
    static constexpr std::size_t default_capacity = 4096;

    // Allocates the ring (zeroed): not on the audio thread. capacity >= 2.
    explicit PlayedNotesBuffer(std::size_t capacity = default_capacity);

    PlayedNotesBuffer(const PlayedNotesBuffer&) = delete;
    PlayedNotesBuffer& operator=(const PlayedNotesBuffer&) = delete;

    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

    // Writer (audio) thread only. Appends one event; the oldest is dropped
    // when the ring is full. No allocation, no lock.
    void write(const PlayedEvent& event) noexcept;

    // Not concurrently with write() (Engine::prepare()). Forgets every event
    // written so far; a read in progress drops them too.
    void clear() noexcept;

    // Any thread. Events written since construction (clear() does not reset it).
    [[nodiscard]] std::uint64_t written() const noexcept { return written_.load(std::memory_order_acquire); }

    // Any thread but the writer's. Appends the events held (oldest first,
    // at least the last capacity() - 1 since the last clear()) to `out`.
    // Never blocks the writer. Allocates (out grows): not the audio thread.
    void read(std::vector<PlayedEvent>& out) const;

private:
    struct Slot {
        std::atomic<std::uint64_t> time{0};
        std::atomic<std::uint64_t> beat{0};      // double bits
        std::atomic<std::uint64_t> song_beat{0}; // double bits
        std::atomic<std::uint64_t> packed{0};    // velocity bits | pitch << 32 | on << 40 | playing << 41
    };

    std::size_t capacity_;
    std::unique_ptr<Slot[]> slots_;
    std::atomic<std::uint64_t> written_{0};
    std::atomic<std::uint64_t> cleared_at_{0}; // written() at the last clear()
};

// Pairs note ons with their note offs (events oldest first, as read()
// gives them) and keeps the notes that sound within grid beats
// [from_beat, to_beat): note on before to_beat, and held or note off after
// from_beat (a note of no length at from_beat counts). A note on of a pitch
// already sounding ends that note there (as the voices do); a note off with
// no note on (it was dropped) is ignored. Ordered by note on.
[[nodiscard]] std::vector<PlayedNote> pair_played_notes(std::span<const PlayedEvent> events, double from_beat,
                                                        double to_beat);

} // namespace pun::engine
