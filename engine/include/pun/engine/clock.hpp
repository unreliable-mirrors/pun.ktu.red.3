#pragma once

// Transport clock (ADR 0007, 0012, issue #3).
//
// The engine takes its transport time (sample position, tempo, beat
// position) from a Clock, never from the wall clock (ADR 0008): time moves
// only when the engine renders frames and calls advance(). InternalClock is
// the engine's own transport. A later clock follows something outside the
// engine instead (a plugin host's playhead, MIDI clock, Ableton Link); it
// implements the same interface and may refuse the engine's own transport
// requests, because the outside source is in charge.
//
// Threads: prepare() runs on the control thread while the engine is not
// rendering; every other member runs on the audio thread during render() and
// must follow the real-time rules (ADR 0003): no allocation, locks, I/O or
// waiting.

#include <cstdint>

namespace pun::engine {

// Where the transport is, at one sample.
struct TransportState {
    std::int64_t sample_position = 0; // frames played since the transport origin
    double beat_position = 0.0;       // quarter-note beats since the origin
    double tempo_bpm = 120.0;         // quarter notes per minute
    std::uint32_t beats_per_bar = 4;  // time signature numerator (stub: always 4/4 for now)
    bool playing = false;

    // Bars since the origin, fractional (bar 0 is the first bar).
    [[nodiscard]] constexpr double bar_position() const noexcept
    {
        return beats_per_bar == 0 ? 0.0 : beat_position / static_cast<double>(beats_per_bar);
    }
};

class Clock {
public:
    virtual ~Clock() = default;

    // Control thread, from Engine::prepare(). Called again whenever the
    // engine is re-prepared, possibly with a different rate.
    virtual void prepare(double sample_rate) = 0;

    // Audio thread, once at the start of every engine block before anything
    // else, with the block's length. An external clock reads its source's
    // position for the block here; the internal clock does nothing.
    virtual void begin_block(std::uint32_t frames) noexcept { (void)frames; }

    // Audio thread. The transport at the next frame the engine will render.
    [[nodiscard]] virtual TransportState state() const noexcept = 0;

    // Audio thread. The engine rendered `frames` more frames.
    virtual void advance(std::uint32_t frames) noexcept = 0;

    // Audio thread. Transport requests from commands, at the exact sample the
    // command is due. Each returns true if the clock acted on it (the engine
    // then reports the change); a clock that follows an outside source may
    // return false.
    virtual bool start() noexcept = 0;
    virtual bool stop() noexcept = 0;
    virtual bool set_tempo(double bpm) noexcept = 0;
};

// The engine's own transport: starts stopped at position 0, 120 BPM, 4/4.
//
// Beat position is computed from the sample position and the last tempo
// change (anchor + elapsed samples * tempo), not accumulated per call, so it
// is the same however the frames were split into blocks.
class InternalClock final : public Clock {
public:
    static constexpr double min_tempo_bpm = 1.0;
    static constexpr double max_tempo_bpm = 999.0;

    InternalClock() noexcept = default;

    // A new rate keeps the beat position, tempo and play state; the sample
    // position is rescaled so the same time in seconds has passed.
    void prepare(double sample_rate) override;

    [[nodiscard]] TransportState state() const noexcept override;
    void advance(std::uint32_t frames) noexcept override;

    // Start plays from the current position; stop pauses there. Both return
    // false when the transport is already in that state.
    bool start() noexcept override;
    bool stop() noexcept override;

    // Takes effect from the next frame. Refuses values outside
    // [min_tempo_bpm, max_tempo_bpm] (and NaN).
    bool set_tempo(double bpm) noexcept override;

    // Control thread while not rendering, or the audio thread: moves the
    // transport to `sample_position` (beats follow at the current tempo).
    void locate(std::int64_t sample_position) noexcept;

    [[nodiscard]] double sample_rate() const noexcept { return sample_rate_; }

private:
    [[nodiscard]] double beats_at(std::int64_t sample_position) const noexcept;
    void reanchor() noexcept;

    double sample_rate_ = 48000.0;
    std::int64_t position_ = 0;
    std::int64_t anchor_position_ = 0;
    double anchor_beat_ = 0.0;
    double tempo_bpm_ = 120.0;
    std::uint32_t beats_per_bar_ = 4;
    bool playing_ = false;
};

} // namespace pun::engine
