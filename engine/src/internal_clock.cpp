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
    grid_anchor_frame_ = rescale(grid_anchor_frame_, ratio);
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
    s.tempo_bpm = grid_pending_tempo_bpm_;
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
    g.tempo_bpm = grid_tempo_bpm_;
    g.next_tempo_bpm = grid_pending_tempo_bpm_;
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
        if (grid_pending_tempo_bpm_ != grid_tempo_bpm_) {
            grid_tempo_bpm_ = grid_pending_tempo_bpm_;
            grid_anchor_frame_ = grid_next_beat_frame_;
            grid_anchor_beat_ = grid_next_beat_;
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
    grid_pending_tempo_bpm_ = bpm; // grid and transport follow from the grid's next beat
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
    const double frames_per_beat = 60.0 * sample_rate_ / grid_tempo_bpm_;
    return grid_anchor_frame_ + std::llround(static_cast<double>(beat - grid_anchor_beat_) * frames_per_beat);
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
