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
    const double beat = beats_at(position_);
    position_ = rescale(position_, ratio);
    sample_rate_ = sample_rate;
    anchor_position_ = position_;
    anchor_beat_ = beat;

    // The grid keeps its bar, beat and phase: the same time in seconds.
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
    s.beat_position = beats_at(position_);
    s.tempo_bpm = tempo_bpm_;
    s.beats_per_bar = beats_per_bar_;
    s.playing = playing_;
    return s;
}

GridState InternalClock::grid() const noexcept
{
    GridState g;
    g.tempo_bpm = grid_tempo_bpm_;
    g.next_tempo_bpm = grid_pending_tempo_bpm_;
    g.beats_per_bar = beats_per_bar_;
    g.next_beat = grid_next_beat_;
    g.frames_to_next_beat = grid_next_beat_frame_ - grid_frame_;
    if (grid_next_beat_ > 0) {
        const auto into = static_cast<double>(grid_frame_ - grid_last_beat_frame_);
        const auto length = static_cast<double>(grid_next_beat_frame_ - grid_last_beat_frame_);
        g.beat_position = static_cast<double>(grid_next_beat_ - 1) + into / length;
    }
    return g;
}

void InternalClock::advance(std::uint32_t frames) noexcept
{
    if (playing_) {
        position_ += frames;
    }
    grid_frame_ += frames;
    // Every beat whose frame has now been rendered: the tempo asked for since
    // the last one starts there, and the following beat is placed from it.
    while (grid_frame_ > grid_next_beat_frame_) {
        if (grid_pending_tempo_bpm_ != grid_tempo_bpm_) {
            grid_tempo_bpm_ = grid_pending_tempo_bpm_;
            grid_anchor_frame_ = grid_next_beat_frame_;
            grid_anchor_beat_ = grid_next_beat_;
        }
        grid_last_beat_frame_ = grid_next_beat_frame_;
        ++grid_next_beat_;
        grid_next_beat_frame_ = std::max(grid_beat_frame(grid_next_beat_), grid_last_beat_frame_ + 1);
    }
}

bool InternalClock::start() noexcept
{
    if (playing_) {
        return false;
    }
    playing_ = true;
    return true;
}

bool InternalClock::stop() noexcept
{
    if (!playing_) {
        return false;
    }
    playing_ = false;
    return true;
}

bool InternalClock::set_tempo(double bpm) noexcept
{
    if (!(bpm >= min_tempo_bpm && bpm <= max_tempo_bpm)) {
        return false;
    }
    reanchor();
    tempo_bpm_ = bpm;
    grid_pending_tempo_bpm_ = bpm; // the grid follows from its next beat
    return true;
}

void InternalClock::locate(std::int64_t sample_position) noexcept
{
    const double beat = beats_at(sample_position);
    position_ = sample_position;
    anchor_position_ = sample_position;
    anchor_beat_ = beat;
}

double InternalClock::beats_at(std::int64_t sample_position) const noexcept
{
    const auto elapsed = static_cast<double>(sample_position - anchor_position_);
    return anchor_beat_ + elapsed * tempo_bpm_ / (60.0 * sample_rate_);
}

void InternalClock::reanchor() noexcept
{
    anchor_beat_ = beats_at(position_);
    anchor_position_ = position_;
}

std::int64_t InternalClock::grid_beat_frame(std::int64_t beat) const noexcept
{
    const double frames_per_beat = 60.0 * sample_rate_ / grid_tempo_bpm_;
    return grid_anchor_frame_ + std::llround(static_cast<double>(beat - grid_anchor_beat_) * frames_per_beat);
}

} // namespace pun::engine
