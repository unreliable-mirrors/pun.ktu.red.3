// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Beats to time, with a tempo per scene (issue #339, ADR 0370).
//
// A TempoMap says how long the beats from one beat on take: at one tempo, or
// ramping to it. A ramp is linear in beats: `beats` beats after its start the
// tempo is exactly `to`, and half way there it is half way between. The bar
// grid (InternalClock) places every beat boundary on it; SongTimeline adds
// up a song's length with the same arithmetic, so an export's last bar line
// is the engine's frame.
//
// Real-time safe: no allocation but SongTimeline's.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace pun::engine {

struct TempoMap {
    double beat = 0.0;   // where it starts
    double from = 120.0; // the tempo there
    double to = 120.0;   // the tempo `beats` beats on, and from then on
    double beats = 0.0;  // the ramp's length (0: at `to` from the start)

    // At one tempo from `at` on.
    [[nodiscard]] bool steady_at(double at) const noexcept { return from == to || at >= beat + beats; }

    [[nodiscard]] double tempo_at(double at) const noexcept
    {
        const double d = at - beat;
        if (from == to || d >= beats) {
            return to;
        }
        return d <= 0.0 ? from : from + (to - from) * (d / beats);
    }

    // Frames (at `rate` per second) from the start to beat `at`; before the
    // start, at `from`.
    [[nodiscard]] double frames(double at, double rate) const noexcept
    {
        const double d = at - beat;
        if (from == to || beats <= 0.0) {
            return d * (60.0 * rate / to);
        }
        if (d <= 0.0) {
            return d * (60.0 * rate / from);
        }
        const double ramped = d < beats ? d : beats;
        const double change = to - from;
        const double in_ramp = 60.0 * rate * beats / change * std::log1p(change * ramped / (beats * from));
        return d > beats ? in_ramp + (d - beats) * (60.0 * rate / to) : in_ramp;
    }

    // The tempo that takes as long over [a, b] (a < b).
    [[nodiscard]] double mean_tempo(double a, double b) const noexcept
    {
        if (steady_at(a)) {
            return to;
        }
        return 60.0 * (b - a) / (frames(b, 1.0) - frames(a, 1.0));
    }

    // From `at` on: to `bpm` over `ramp` beats (0: a jump), from the tempo
    // there. Already steady at `bpm`: this map itself.
    [[nodiscard]] TempoMap then(double at, double bpm, double ramp) const noexcept
    {
        if (steady_at(at) && to == bpm) {
            return *this;
        }
        if (!(ramp > 0.0)) {
            return {at, bpm, bpm, 0.0};
        }
        return {at, tempo_at(at), bpm, ramp};
    }

    friend bool operator==(const TempoMap&, const TempoMap&) = default;
};

// Where the bar lines of a run of scenes fall (the SONG CHAIN played once,
// from a bar line). Control thread (allocates).
class SongTimeline {
public:
    static constexpr double default_rate = 48000.0;

    explicit SongTimeline(double start_bpm, double rate = default_rate) : rate_(rate)
    {
        sections_.push_back({0, {0.0, start_bpm, start_bpm, 0.0}});
    }

    // From the end on, as a scene launched there: to `bpm` over `ramp_beats`.
    void tempo(double bpm, double ramp_beats)
    {
        const double at = static_cast<double>(beats_);
        const Section& last = sections_.back();
        const TempoMap next = last.map.then(at, bpm, ramp_beats);
        if (!(next == last.map)) {
            sections_.push_back({frame_at(at), next});
        }
    }
    void add_beats(std::uint64_t beats) noexcept { beats_ += beats; }

    [[nodiscard]] std::uint64_t beats() const noexcept { return beats_; }
    [[nodiscard]] double rate() const noexcept { return rate_; }
    // The grid's frame of beat `at` (a whole one; between two: near it).
    [[nodiscard]] std::int64_t frame_at(double at) const noexcept
    {
        const Section& s = section(at);
        return s.frame + std::llround(s.map.frames(at, rate_));
    }
    [[nodiscard]] double seconds_at(double at) const noexcept { return static_cast<double>(frame_at(at)) / rate_; }
    [[nodiscard]] std::int64_t frames() const noexcept { return frame_at(static_cast<double>(beats_)); }
    [[nodiscard]] double seconds() const noexcept { return seconds_at(static_cast<double>(beats_)); }
    // The map in force at beat `at` (a change there counts).
    [[nodiscard]] const TempoMap& map_at(double at) const noexcept { return section(at).map; }

private:
    struct Section {
        std::int64_t frame = 0; // of map.beat
        TempoMap map;
    };
    [[nodiscard]] const Section& section(double at) const noexcept
    {
        std::size_t i = sections_.size() - 1;
        while (i > 0 && sections_[i].map.beat > at) {
            --i;
        }
        return sections_[i];
    }

    double rate_;
    std::uint64_t beats_ = 0;
    std::vector<Section> sections_;
};

} // namespace pun::engine
