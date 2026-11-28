// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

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

// Where the transport is, at one sample. The transport follows the bar
// grid (issue #30, ADR 0061): PLAY starts it on the grid's next bar line,
// and while it plays its beat position is the grid's, counted from that bar
// line, so bar lines and beats always coincide.
struct TransportState {
    std::int64_t sample_position = 0; // frames played since the last start (held while stopped)
    double beat_position = 0.0;       // quarter-note beats since the last start (held while stopped)
    double tempo_bpm = 120.0;         // the tempo asked for: grid and transport follow it from the next beat
    std::uint32_t beats_per_bar = 4;  // time signature numerator (stub: always 4/4 for now)
    bool playing = false;
    bool armed = false;               // PLAY pressed; starts on the grid's next bar line

    // Bars since the origin, fractional (bar 0 is the first bar).
    [[nodiscard]] constexpr double bar_position() const noexcept
    {
        return beats_per_bar == 0 ? 0.0 : beat_position / static_cast<double>(beats_per_bar);
    }
};

// The bar grid (issue #19, ADR 0021): bars and beats that run whether or
// not the transport plays, so STOP can wait for a bar line while nothing
// plays. Beat boundaries fall on whole frames; between two of them the beat
// position moves linearly. A tempo change moves the grid from the next beat
// on: the beat in progress keeps its length and the bar count never jumps.
struct GridState {
    double beat_position = 0.0;            // beats since the grid's origin, at the next frame
    double tempo_bpm = 120.0;              // the tempo of the beat in progress
    std::uint32_t beats_per_bar = 4;
    std::int64_t next_beat = 0;            // index of the next beat boundary (beat 0 is the origin)
    std::int64_t frames_to_next_beat = 0;  // frames from the next frame to it: 0 = the next frame is that beat
    double next_tempo_bpm = 120.0;         // the tempo from the next beat on (a change waits for it)
    // Frames from the beat in progress's boundary to the next one (its length;
    // issue #32: clips place ticks within it). 0: unknown (before beat 0, or a
    // clock that doesn't say; the engine then estimates it from the tempo).
    std::int64_t beat_frames = 0;

    [[nodiscard]] constexpr double bar_position() const noexcept
    {
        return beats_per_bar == 0 ? 0.0 : beat_position / static_cast<double>(beats_per_bar);
    }
    // The next boundary's bar (0-based) and beat within it (0 = the bar line).
    [[nodiscard]] constexpr std::int64_t next_bar() const noexcept
    {
        return beats_per_bar == 0 ? 0 : next_beat / static_cast<std::int64_t>(beats_per_bar);
    }
    [[nodiscard]] constexpr std::uint32_t next_beat_in_bar() const noexcept
    {
        return beats_per_bar == 0 ? 0u
                                  : static_cast<std::uint32_t>(next_beat % static_cast<std::int64_t>(beats_per_bar));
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

    // Audio thread. The bar grid at the next frame the engine will render.
    // It moves with every rendered frame, playing or not. The engine splits
    // advance() at each beat boundary and reports the boundary at its frame;
    // a clock must make frames_to_next_beat shrink as frames advance.
    [[nodiscard]] virtual GridState grid() const noexcept = 0;

    // Audio thread. The engine rendered `frames` more frames (the transport
    // moves only while playing; the grid always).
    virtual void advance(std::uint32_t frames) noexcept = 0;

    // Audio thread. Transport requests from commands, at the exact sample the
    // command is due. Each returns true if the clock acted on it (the engine
    // then reports the change); a clock that follows an outside source may
    // return false. A start may only arm the transport (state().armed): the
    // engine then reports the start when an advance() past a bar line turns
    // it playing.
    virtual bool start() noexcept = 0;
    virtual bool stop() noexcept = 0;
    virtual bool set_tempo(double bpm) noexcept = 0;
};

// The engine's own transport: starts stopped at position 0, 120 BPM, 4/4.
//
// Its bar grid starts with beat 0 (bar 0's bar line) at the first frame
// after construction and runs on its own frame count, playing or not; it is
// not reset by start, stop or prepare (a new rate keeps its bar, beat and
// phase). Beat k falls on the frame nearest
// anchor frame + (k - anchor beat) x 60 x rate / tempo, where the anchor is
// the beat the current tempo started on, so frames do not drift and are the
// same for any block sizes.
//
// The transport follows the grid (issue #30, ADR 0061): it is the one source
// of musical time. start() arms the transport, which starts playing at the
// grid's next bar line (at once if the next frame is a bar line); while it
// plays, its beat position is the grid's minus the bar line it started on,
// so it is the same however the frames were split into blocks. A set_tempo
// takes effect from the grid's next beat, for the grid and the transport
// alike: the beat in progress keeps its length.
class InternalClock final : public Clock {
public:
    static constexpr double min_tempo_bpm = 1.0;
    static constexpr double max_tempo_bpm = 999.0;

    InternalClock() noexcept = default;

    // A new rate keeps the beat positions, tempo and play state; the sample
    // position is rescaled so the same time in seconds has passed.
    void prepare(double sample_rate) override;

    [[nodiscard]] TransportState state() const noexcept override;
    [[nodiscard]] GridState grid() const noexcept override;
    void advance(std::uint32_t frames) noexcept override;

    // PLAY: arms the transport, which then starts from position 0 at the
    // grid's next bar line; at once (not armed) when the next frame is a bar
    // line. False while playing or already armed (PLAY again while armed
    // stays armed). STOP: stops at once, holding the position for a
    // readout; while armed it disarms. False when neither playing nor armed.
    bool start() noexcept override;
    bool stop() noexcept override;

    // Takes effect from the grid's next beat (a request at a beat's own
    // frame starts at that beat). Refuses values outside
    // [min_tempo_bpm, max_tempo_bpm] (and NaN).
    bool set_tempo(double bpm) noexcept override;

    [[nodiscard]] double sample_rate() const noexcept { return sample_rate_; }

private:
    [[nodiscard]] std::int64_t grid_beat_frame(std::int64_t beat) const noexcept;
    void begin_playing(std::int64_t beat) noexcept;

    // The bar grid, in its own frames (every frame advanced, playing or not).
    std::int64_t grid_frame_ = 0;        // the next frame
    std::int64_t grid_anchor_frame_ = 0; // the frame of the beat the grid tempo started on
    std::int64_t grid_anchor_beat_ = 0;
    std::int64_t grid_next_beat_ = 0;
    std::int64_t grid_next_beat_frame_ = 0;
    std::int64_t grid_last_beat_frame_ = 0; // frame of beat grid_next_beat_ - 1 (unused while next is 0)
    double grid_tempo_bpm_ = 120.0;
    double grid_pending_tempo_bpm_ = 120.0; // applies at the next beat

    double sample_rate_ = 48000.0;
    // The transport, on the grid.
    std::int64_t position_ = 0;          // frames played since the last start
    std::int64_t start_beat_ = 0;        // the grid beat (a bar line) the transport last started on
    double stopped_beat_ = 0.0;          // the transport beat held while stopped
    std::uint32_t beats_per_bar_ = 4;
    bool playing_ = false;
    bool armed_ = false;
};

} // namespace pun::engine
