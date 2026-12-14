// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/clock.hpp>

#include <algorithm>
#include <cmath>

namespace pun::engine {

namespace {

std::int64_t rescale(std::int64_t frames, double ratio) noexcept
{
    return std::llround(static_cast<double>(frames) * ratio);
}

} // namespace

void InternalClock::prepare(double sample_rate)
{
    if (!(sample_rate > 0.0) || sample_rate == sample_rate_) {
        return;
    }
    const double ratio = sample_rate / sample_rate_;
    position_ = rescale(position_, ratio);
    sample_rate_ = sample_rate;

    // The grid keeps its bar, beat and phase: the same time in seconds. The
    // transport's beats come from the grid, so they are kept too.
    grid_frame_ = rescale(grid_frame_, ratio);
    map_frame_ = rescale(map_frame_, ratio);
    grid_last_beat_frame_ = rescale(grid_last_beat_frame_, ratio);
    grid_next_beat_frame_ = std::max(grid_beat_frame(grid_next_beat_), grid_frame_);
    if (grid_next_beat_ > 0) {
        grid_last_beat_frame_ = std::min(grid_last_beat_frame_, grid_frame_);
        grid_next_beat_frame_ = std::max(grid_next_beat_frame_, grid_last_beat_frame_ + 1);
    }
}

TransportState InternalClock::state() const noexcept
{
    TransportState s;
    s.sample_position = position_;
    s.beat_position = playing_ ? grid().beat_position - static_cast<double>(start_beat_) : stopped_beat_;
    // The tempo from the next beat on; in a ramp, the beat in progress's.
    const auto next = static_cast<double>(grid_next_beat_);
    if (has_next_) {
        s.tempo_bpm = next_map_.mean_tempo(next, next + 1.0);
    } else if (grid_next_beat_frame_ == grid_frame_) {
        s.tempo_bpm = map_.mean_tempo(next, next + 1.0);
    } else {
        s.tempo_bpm = map_.mean_tempo(next - 1.0, next);
    }
    s.beats_per_bar = beats_per_bar_;
    s.playing = playing_;
    s.armed = armed_;
    if (playing_) {
        if (meter_beat_ > start_beat_) {
            s.meter_beat = static_cast<double>(meter_beat_ - start_beat_);
            s.meter_bar = meter_bar_ - start_bar_;
        }
    } else {
        s.meter_beat = stopped_meter_beat_;
        s.meter_bar = stopped_meter_bar_;
    }
    return s;
}

GridState InternalClock::grid() const noexcept
{
    GridState g;
    const auto next = static_cast<double>(grid_next_beat_);
    g.tempo_bpm = grid_next_beat_ > 0 ? map_.mean_tempo(next - 1.0, next) : map_.from;
    g.next_tempo_bpm = (has_next_ ? next_map_ : map_).mean_tempo(next, next + 1.0);
    g.beats_per_bar = beats_per_bar_;
    g.next_beats_per_bar = pending_beats_per_bar_;
    g.meter_beat = meter_beat_;
    g.meter_bar = meter_bar_;
    g.next_beat = grid_next_beat_;
    g.frames_to_next_beat = grid_next_beat_frame_ - grid_frame_;
    if (grid_next_beat_ > 0) {
        const auto into = static_cast<double>(grid_frame_ - grid_last_beat_frame_);
        const auto length = static_cast<double>(grid_next_beat_frame_ - grid_last_beat_frame_);
        g.beat_position = static_cast<double>(grid_next_beat_ - 1) + into / length;
        g.beat_frames = grid_next_beat_frame_ - grid_last_beat_frame_;
    }
    return g;
}

void InternalClock::advance(std::uint32_t frames) noexcept
{
    const std::int64_t end = grid_frame_ + frames;
    std::int64_t played_from = playing_ ? grid_frame_ : end;
    // Every beat whose frame is now rendered: the meter asked for starts on
    // it if it is a bar line (ADR 0323), and an armed transport too; the
    // tempo asked for since the last beat starts there, and the following
    // beat is placed from it.
    while (grid_next_beat_frame_ < end) {
        const bool bar_line = is_bar_line(grid_next_beat_);
        if (bar_line && pending_beats_per_bar_ != beats_per_bar_) {
            meter_bar_ = bar_of(grid_next_beat_);
            meter_beat_ = grid_next_beat_;
            beats_per_bar_ = pending_beats_per_bar_;
        }
        if (armed_ && bar_line) {
            begin_playing(grid_next_beat_);
            played_from = grid_next_beat_frame_;
        }
        if (has_next_) {
            has_next_ = false;
            map_ = next_map_;
            map_frame_ = grid_next_beat_frame_;
        }
        grid_last_beat_frame_ = grid_next_beat_frame_;
        ++grid_next_beat_;
        grid_next_beat_frame_ = std::max(grid_beat_frame(grid_next_beat_), grid_last_beat_frame_ + 1);
    }
    grid_frame_ = end;
    position_ += end - played_from;
}

bool InternalClock::start() noexcept
{
    if (playing_ || armed_) {
        return false; // PLAY again while armed stays armed
    }
    const bool on_bar_line = grid_next_beat_frame_ == grid_frame_ && is_bar_line(grid_next_beat_);
    if (on_bar_line) {
        begin_playing(grid_next_beat_);
    } else {
        armed_ = true;
    }
    return true;
}

bool InternalClock::stop() noexcept
{
    if (playing_) {
        const TransportState s = state();
        stopped_beat_ = s.beat_position;
        stopped_meter_beat_ = s.meter_beat;
        stopped_meter_bar_ = s.meter_bar;
        playing_ = false;
        return true;
    }
    if (armed_) {
        armed_ = false;
        return true;
    }
    return false;
}

bool InternalClock::set_tempo(double bpm) noexcept
{
    if (!(bpm >= min_tempo_bpm && bpm <= max_tempo_bpm)) {
        return false;
    }
    // Grid and transport follow from the grid's next beat; a ramp ends there.
    next_map_ = map_.then(static_cast<double>(grid_next_beat_), bpm, 0.0);
    has_next_ = !(next_map_ == map_);
    return true;
}

bool InternalClock::ramp_tempo(double bpm, double beats) noexcept
{
    if (!(bpm >= min_tempo_bpm && bpm <= max_tempo_bpm) || !(beats >= 0.0)) {
        return false;
    }
    if (grid_next_beat_frame_ == grid_frame_) { // the next frame is a beat: from it on
        next_map_ = (has_next_ ? next_map_ : map_).then(static_cast<double>(grid_next_beat_), bpm, beats);
        has_next_ = !(next_map_ == map_);
        return true;
    }
    // Inside a beat: it goes on from where it is, its boundaries placed
    // around this frame so that it still moves linearly between them.
    const double phase = static_cast<double>(grid_frame_ - grid_last_beat_frame_) /
                         static_cast<double>(grid_next_beat_frame_ - grid_last_beat_frame_);
    const double at = static_cast<double>(grid_next_beat_ - 1) + phase;
    TempoMap m = map_.then(at, bpm, beats);
    if (has_next_) { // a tempo asked for in this beat: the ramp starts from it
        m = {at, beats > 0.0 ? next_map_.from : bpm, bpm, beats};
        has_next_ = false;
    } else if (m == map_) {
        return true;
    }
    map_ = m;
    map_frame_ = grid_frame_;
    const std::int64_t to_next =
        std::max<std::int64_t>(1, std::llround(map_.frames(static_cast<double>(grid_next_beat_), sample_rate_)));
    // Rounded up: the phase never goes back.
    const double into = phase * static_cast<double>(to_next) / (1.0 - phase);
    grid_last_beat_frame_ = grid_frame_ - std::max<std::int64_t>(1, static_cast<std::int64_t>(std::ceil(into - 1e-9)));
    grid_next_beat_frame_ = grid_frame_ + to_next;
    return true;
}

bool InternalClock::set_beats_per_bar(std::uint32_t beats_per_bar) noexcept
{
    if (!valid_beats_per_bar(beats_per_bar)) {
        return false;
    }
    pending_beats_per_bar_ = beats_per_bar; // from the grid's next bar line in the old meter
    return true;
}

std::int64_t InternalClock::grid_beat_frame(std::int64_t beat) const noexcept
{
    return map_frame_ + std::llround(map_.frames(static_cast<double>(beat), sample_rate_));
}

bool InternalClock::is_bar_line(std::int64_t beat) const noexcept
{
    return beats_per_bar_ > 0 &&
           clock_detail::floor_mod(beat - meter_beat_, static_cast<std::int64_t>(beats_per_bar_)) == 0;
}

std::int64_t InternalClock::bar_of(std::int64_t beat) const noexcept
{
    return beats_per_bar_ == 0
               ? 0
               : meter_bar_ + clock_detail::floor_div(beat - meter_beat_, static_cast<std::int64_t>(beats_per_bar_));
}

void InternalClock::begin_playing(std::int64_t beat) noexcept
{
    armed_ = false;
    playing_ = true;
    start_beat_ = beat;
    start_bar_ = bar_of(beat);
    position_ = 0;
    stopped_beat_ = 0.0;
    stopped_meter_beat_ = 0.0;
    stopped_meter_bar_ = 0;
}

} // namespace pun::engine
