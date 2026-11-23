#pragma once

// Commands from the UI/control thread to the audio thread (ADR 0003,
// issue #2). Fixed-size, trivially copyable, carried by CommandQueue.
//
// Read a Command by switching on `type` and then reading only the matching
// member of `payload`. Build one with the make_* functions.

#include <pun/engine/spsc_queue.hpp>

#include <cstdint>
#include <type_traits>

namespace pun::engine {

using ParameterId = std::uint32_t;

enum class CommandType : std::uint8_t {
    note_on,
    note_off,
    set_parameter,
    transport,
    set_tempo,
};

enum class TransportAction : std::uint8_t {
    start,
    stop,
};

struct NoteOnCommand {
    std::uint8_t note;  // MIDI note number, 0-127
    float velocity;     // 0.0-1.0
};

struct NoteOffCommand {
    std::uint8_t note;
};

struct SetParameterCommand {
    ParameterId parameter;
    float value;
};

struct TransportCommand {
    TransportAction action; // start: play from the current position; stop: pause there
};

struct SetTempoCommand {
    double bpm; // quarter notes per minute; the clock ignores values it cannot follow
};

struct Command {
    CommandType type;
    // Sample-accurate timing (ADR 0003, 0016): delay in samples from the start
    // of the engine block in which the audio thread takes the command off the
    // queue. 0 = "as soon as possible" (the start of the next block), which is
    // what live input from the UI uses. An offset at or beyond that block's
    // length is not clamped: the engine holds the command and applies it at
    // exactly that sample in a later block (see Engine).
    std::uint32_t sample_offset;
    union Payload {
        NoteOnCommand note_on;
        NoteOffCommand note_off;
        SetParameterCommand set_parameter;
        TransportCommand transport;
        SetTempoCommand set_tempo;
    } payload;

    [[nodiscard]] static constexpr Command make_note_on(std::uint8_t note, float velocity,
                                                        std::uint32_t sample_offset = 0) noexcept
    {
        Command c{CommandType::note_on, sample_offset, {}};
        c.payload.note_on = NoteOnCommand{note, velocity};
        return c;
    }

    [[nodiscard]] static constexpr Command make_note_off(std::uint8_t note,
                                                         std::uint32_t sample_offset = 0) noexcept
    {
        Command c{CommandType::note_off, sample_offset, {}};
        c.payload.note_off = NoteOffCommand{note};
        return c;
    }

    [[nodiscard]] static constexpr Command make_set_parameter(ParameterId parameter, float value,
                                                              std::uint32_t sample_offset = 0) noexcept
    {
        Command c{CommandType::set_parameter, sample_offset, {}};
        c.payload.set_parameter = SetParameterCommand{parameter, value};
        return c;
    }

    [[nodiscard]] static constexpr Command make_transport(TransportAction action,
                                                          std::uint32_t sample_offset = 0) noexcept
    {
        Command c{CommandType::transport, sample_offset, {}};
        c.payload.transport = TransportCommand{action};
        return c;
    }

    [[nodiscard]] static constexpr Command make_set_tempo(double bpm, std::uint32_t sample_offset = 0) noexcept
    {
        Command c{CommandType::set_tempo, sample_offset, {}};
        c.payload.set_tempo = SetTempoCommand{bpm};
        return c;
    }
};

static_assert(std::is_trivially_copyable_v<Command>);
static_assert(sizeof(Command) <= 16, "keep commands small: they are copied through the ring buffer");

// UI/control thread (producer) -> audio thread (consumer).
using CommandQueue = SpscQueue<Command>;

} // namespace pun::engine
