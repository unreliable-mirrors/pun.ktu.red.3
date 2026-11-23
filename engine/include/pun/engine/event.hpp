#pragma once

// Events from the audio thread to the UI thread (ADR 0003, issue #2).
// Fixed-size, trivially copyable, carried by EventQueue. Playhead, launched
// clips and meters join later.
//
// Read an Event by switching on `type` and then reading only the matching
// member of `payload`. Build one with the make_* functions.

#include <pun/engine/spsc_queue.hpp>

#include <cstdint>
#include <type_traits>

namespace pun::engine {

enum class EventType : std::uint8_t {
    voice_count,
    cpu_load,
};

struct VoiceCountEvent {
    std::uint32_t active_voices;
};

struct CpuLoadEvent {
    // Render time of a block divided by the block's duration: 1.0 means the
    // deadline was reached.
    float load;
};

struct Event {
    EventType type;
    union Payload {
        VoiceCountEvent voice_count;
        CpuLoadEvent cpu_load;
    } payload;

    [[nodiscard]] static constexpr Event make_voice_count(std::uint32_t active_voices) noexcept
    {
        Event e{EventType::voice_count, {}};
        e.payload.voice_count = VoiceCountEvent{active_voices};
        return e;
    }

    [[nodiscard]] static constexpr Event make_cpu_load(float load) noexcept
    {
        Event e{EventType::cpu_load, {}};
        e.payload.cpu_load = CpuLoadEvent{load};
        return e;
    }
};

static_assert(std::is_trivially_copyable_v<Event>);
static_assert(sizeof(Event) <= 16, "keep events small: they are copied through the ring buffer");

// Audio thread (producer) -> UI thread (consumer).
using EventQueue = SpscQueue<Event>;

} // namespace pun::engine
