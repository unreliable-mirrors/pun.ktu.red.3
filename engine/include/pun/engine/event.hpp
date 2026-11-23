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
// without one. Track levels (issue #13) are posted per track with a live
// source, after the input levels.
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
    key,            // the zone's key note: analysing, detected, unknown or set by hand (issue #12)
    root_set,       // SET ROOT took a played note as the root; the note was not sounded (issue #12)
    track_level,    // per track with a live source, once per engine block: its source's peak (issue #13)
    beat,           // a beat boundary of the bar grid, at its exact frame, playing or not (issue #19)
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

// Where the root in effect comes from (issue #12).
enum class RootOrigin : std::uint8_t {
    given,    // the zone's own root_key / fine_tune_cents (before the first analysis lands)
    detected, // pitch detection on the shaped sound
    unknown,  // detection was not confident: the sound plays at its own pitch on C3 (60)
    by_hand,  // - / +, fine or SET ROOT; wins over detection until the source changes
};

// The key note of the zone's sound, posted when it or the analysis state
// changes (the ANALYZING... -> KEY step of the post-take checklist, ADR
// 0021, 0025). Not posted by the audio thread: sample_time is 0.
struct KeyEvent {
    std::uint8_t root_note;   // the root in effect
    RootOrigin origin;
    bool analyzing;           // an analysis of a newer sound is on its way
    bool detected;            // the last analysis landed and was confident
    float root_cents;         // the sound's pitch above root_note, in cents (the zone's fine tune is minus this)
    float confidence;         // of the last analysis, 0..1 (0 before one)
};

// The source level of a track with a live source (inputs or master),
// per engine block at its first sample (issue #13). A mono source has
// right == left.
struct TrackLevelEvent {
    std::uint32_t track;
    float left;  // peak absolute value in the block
    float right;
};

// A beat boundary of the bar grid (issue #19), posted at the boundary's
// exact frame whether or not the transport plays. beat == 0 is a bar line.
struct BeatEvent {
    std::uint32_t bar;           // 0-based bars since the grid's origin
    std::uint32_t beat;          // 0-based beat within the bar
    std::uint32_t beats_per_bar;
    float tempo_bpm;             // the tempo from this beat on

    [[nodiscard]] constexpr bool bar_line() const noexcept { return beat == 0; }
};

struct RootSetEvent {
    std::uint8_t note; // the note that became the root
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
        KeyEvent key;
        RootSetEvent root_set;
        TrackLevelEvent track_level;
        BeatEvent beat;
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

    [[nodiscard]] static constexpr Event make_key(const KeyEvent& key, std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::key, sample_time, {}};
        e.payload.key = key;
        return e;
    }

    [[nodiscard]] static constexpr Event make_root_set(std::uint8_t note, std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::root_set, sample_time, {}};
        e.payload.root_set = RootSetEvent{note};
        return e;
    }

    [[nodiscard]] static constexpr Event make_track_level(std::uint32_t track, float left, float right,
                                                          std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::track_level, sample_time, {}};
        e.payload.track_level = TrackLevelEvent{track, left, right};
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

    [[nodiscard]] static constexpr Event make_beat(std::uint32_t bar, std::uint32_t beat, std::uint32_t beats_per_bar,
                                                   float tempo_bpm, std::int64_t sample_time = 0) noexcept
    {
        Event e{EventType::beat, sample_time, {}};
        e.payload.beat = BeatEvent{bar, beat, beats_per_bar, tempo_bpm};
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
