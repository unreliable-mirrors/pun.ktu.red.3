// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/played_notes.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <stdexcept>

namespace pun::engine {

PlayedNotesBuffer::PlayedNotesBuffer(std::size_t capacity) : capacity_(capacity)
{
    if (capacity < 2) {
        throw std::invalid_argument("PlayedNotesBuffer: capacity of at least 2 events");
    }
    // Value-initialised (zeroed): every page is touched here, not on the
    // audio thread's first pass.
    slots_ = std::make_unique<Slot[]>(capacity_);
}

void PlayedNotesBuffer::write(const PlayedEvent& e) noexcept
{
    const std::uint64_t w = written_.load(std::memory_order_relaxed); // only this thread stores it
    // Seqlock: a reader that sees any of this slot's new values then sees
    // written() >= w, so it knows event w - capacity() may be overwritten.
    std::atomic_thread_fence(std::memory_order_release);
    Slot& s = slots_[static_cast<std::size_t>(w % capacity_)];
    s.time.store(static_cast<std::uint64_t>(e.sample_time), std::memory_order_relaxed);
    s.beat.store(std::bit_cast<std::uint64_t>(e.beat), std::memory_order_relaxed);
    s.song_beat.store(std::bit_cast<std::uint64_t>(e.song_beat), std::memory_order_relaxed);
    const std::uint64_t packed = static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(e.velocity)) |
                                 (static_cast<std::uint64_t>(e.pitch & 127) << 32) |
                                 (static_cast<std::uint64_t>(e.on ? 1 : 0) << 40) |
                                 (static_cast<std::uint64_t>(e.playing ? 1 : 0) << 41);
    s.packed.store(packed, std::memory_order_relaxed);
    written_.store(w + 1, std::memory_order_release);
}

void PlayedNotesBuffer::clear() noexcept
{
    cleared_at_.store(written_.load(std::memory_order_relaxed), std::memory_order_release);
}

void PlayedNotesBuffer::read(std::vector<PlayedEvent>& out) const
{
    const auto held = static_cast<std::uint64_t>(capacity_ - 1); // the slot being written is not held
    const auto first_intact = [&](std::uint64_t w, std::uint64_t cleared) {
        return std::max(cleared, w > held ? w - held : 0);
    };
    const std::uint64_t w1 = written_.load(std::memory_order_acquire);
    const std::uint64_t lo = first_intact(w1, cleared_at_.load(std::memory_order_acquire));
    if (lo >= w1) {
        return;
    }
    const std::size_t start = out.size();
    out.reserve(start + static_cast<std::size_t>(w1 - lo));
    for (std::uint64_t j = lo; j < w1; ++j) {
        const Slot& s = slots_[static_cast<std::size_t>(j % capacity_)];
        PlayedEvent e;
        e.sample_time = static_cast<std::int64_t>(s.time.load(std::memory_order_relaxed));
        e.beat = std::bit_cast<double>(s.beat.load(std::memory_order_relaxed));
        e.song_beat = std::bit_cast<double>(s.song_beat.load(std::memory_order_relaxed));
        const std::uint64_t packed = s.packed.load(std::memory_order_relaxed);
        e.velocity = std::bit_cast<float>(static_cast<std::uint32_t>(packed & 0xFFFFFFFFu));
        e.pitch = static_cast<std::uint8_t>((packed >> 32) & 127);
        e.on = ((packed >> 40) & 1) != 0;
        e.playing = ((packed >> 41) & 1) != 0;
        out.push_back(e);
    }
    // The copy happens before the second load: an event overwritten (or
    // cleared) meanwhile is now before first_intact().
    std::atomic_thread_fence(std::memory_order_acquire);
    const std::uint64_t lo2 =
        first_intact(written_.load(std::memory_order_relaxed), cleared_at_.load(std::memory_order_relaxed));
    if (lo2 > lo) {
        const auto gone = static_cast<std::ptrdiff_t>(std::min(lo2, w1) - lo);
        out.erase(out.begin() + static_cast<std::ptrdiff_t>(start), out.begin() + static_cast<std::ptrdiff_t>(start) + gone);
    }
}

std::vector<PlayedNote> pair_played_notes(std::span<const PlayedEvent> events, double from_beat, double to_beat)
{
    std::vector<PlayedNote> notes;
    std::array<std::ptrdiff_t, 128> open;
    open.fill(-1);
    const auto end_note = [&](std::uint8_t pitch, const PlayedEvent& e) {
        PlayedNote& n = notes[static_cast<std::size_t>(open[pitch])];
        n.held = false;
        n.off_time = e.sample_time;
        n.off_beat = e.beat;
        n.off_song_beat = e.song_beat;
        n.off_playing = e.playing;
        open[pitch] = -1;
    };
    for (const PlayedEvent& e : events) {
        const std::uint8_t pitch = e.pitch & 127;
        if (open[pitch] >= 0) {
            end_note(pitch, e); // its note off, or a new note on of the same pitch
        }
        if (e.on) {
            PlayedNote n;
            n.pitch = pitch;
            n.velocity = e.velocity;
            n.on_time = e.sample_time;
            n.on_beat = e.beat;
            n.on_song_beat = e.song_beat;
            n.on_playing = e.playing;
            n.held = true;
            open[pitch] = static_cast<std::ptrdiff_t>(notes.size());
            notes.push_back(n);
        }
    }
    std::erase_if(notes, [&](const PlayedNote& n) {
        const bool sounds_after_from = n.held || n.off_beat > from_beat || n.on_beat >= from_beat;
        return !(n.on_beat < to_beat && sounds_after_from);
    });
    return notes;
}

} // namespace pun::engine
