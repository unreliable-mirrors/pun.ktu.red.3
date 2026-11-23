#include <pun/engine/clock.hpp>

#include <cmath>

namespace pun::engine {

void InternalClock::prepare(double sample_rate)
{
    if (!(sample_rate > 0.0) || sample_rate == sample_rate_) {
        return;
    }
    const double beat = beats_at(position_);
    position_ = std::llround(static_cast<double>(position_) * sample_rate / sample_rate_);
    sample_rate_ = sample_rate;
    anchor_position_ = position_;
    anchor_beat_ = beat;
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

void InternalClock::advance(std::uint32_t frames) noexcept
{
    if (playing_) {
        position_ += frames;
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

} // namespace pun::engine
