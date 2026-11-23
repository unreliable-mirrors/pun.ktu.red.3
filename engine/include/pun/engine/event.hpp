#pragma once

// Events from the audio thread to the UI thread (ADR 0003, issue #2).
// Fixed-size, trivially copyable, carried by EventQueue. Launched clips and
// output meters join later.
//
// cpu_load is not measured by the engine: the caller that owns the deadline
// (the device adapter) times render() and posts it with
// Engine::post_cpu_load (issue #5).
//
// Every event carries `sample_time`: the engine sample time (frames rendered
// since the last Engine::prepare) at which it happened. 0 for events built
// without one.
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
    playhead,  // once per engine block, at the block's first sample
    transport, // the transport started, stopped or changed tempo
    input_level, // per input channel, once per engine block that had inputs
    key_not_cached, // a note on a key with no pitch-cache copy, not sounded (issue #9, ADR 0027)
};

struct VoiceCountEvent {
    std::uint32_t active_voices;
};

struct CpuLoadEvent {
    // Render time of a block divided by the block's duration: 1.0 means the
    // deadline was reached.
    float load;
};

struct PlayheadEvent {
    std::int64_t sample_position; // transport position in samples
    double beat_position;         // transport position in quarter-note beats
};

struct TransportEvent {
    double tempo_bpm;
    std::uint32_t beats_per_bar;
    bool playing;
};

struct InputLevelEvent {
    std::uint32_t channel; // index into the input buffers given to render()
    float peak;            // largest absolute sample value in the block
};

struct KeyNotCachedEvent {
    std::uint8_t note; // the key; the pitch cache renders it next
};

struct Event {
    EventType type;
    std::int64_t sample_time;
    union Payload {
        VoiceCountEvent voice_count;
        CpuLoadEvent cpu_load;
        PlayheadEvent playhead;
        TransportEvent transport;
        InputLevelEvent input_level;
        KeyNotCachedEvent key_not_cached;
    } payload;

    [[nodiscard]] static constexpr Event make_input_level(std::uint32_t channel, float peak,
                                                          std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::input_level, sample_time, {}};
        e.payload.input_level = InputLevelEvent{channel, peak};
        return e;
    }

    [[nodiscard]] static constexpr Event make_key_not_cached(std::uint8_t note, std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::key_not_cached, sample_time, {}};
        e.payload.key_not_cached = KeyNotCachedEvent{note};
        return e;
    }

    [[nodiscard]] static constexpr Event make_voice_count(std::uint32_t active_voices,
                                                          std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::voice_count, sample_time, {}};
        e.payload.voice_count = VoiceCountEvent{active_voices};
        return e;
    }

    [[nodiscard]] static constexpr Event make_cpu_load(float load, std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::cpu_load, sample_time, {}};
        e.payload.cpu_load = CpuLoadEvent{load};
        return e;
    }

    [[nodiscard]] static constexpr Event make_playhead(std::int64_t sample_position, double beat_position,
                                                       std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::playhead, sample_time, {}};
        e.payload.playhead = PlayheadEvent{sample_position, beat_position};
        return e;
    }

    [[nodiscard]] static constexpr Event make_transport(double tempo_bpm, std::uint32_t beats_per_bar,
                                                        bool playing, std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::transport, sample_time, {}};
        e.payload.transport = TransportEvent{tempo_bpm, beats_per_bar, playing};
        return e;
    }
};

static_assert(std::is_trivially_copyable_v<Event>);
static_assert(sizeof(Event) <= 32, "keep events small: they are copied through the ring buffer");

// Audio thread (producer) -> UI thread (consumer).
using EventQueue = SpscQueue<Event>;

} // namespace pun::engine
