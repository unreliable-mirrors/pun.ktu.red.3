// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/spectrum_demo.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <numbers>

namespace pun::ui {

namespace {

constexpr double two_pi = 2.0 * std::numbers::pi;

double steady_ms()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

// White noise from the frame number (splitmix64), -1..1: a track's PRE and
// POST hear the same noise.
float noise(std::uint64_t n) noexcept
{
    std::uint64_t z = n + 0x9e3779b97f4a7c15ull;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    z ^= z >> 31;
    return static_cast<float>(static_cast<double>(z >> 11) * (2.0 / 9007199254740992.0) - 1.0);
}

// A one-pole low-pass's coefficient at `hz`.
float one_pole(double hz) noexcept
{
    return static_cast<float>(1.0 - std::exp(-two_pi * hz / DemoAnalysisTaps::rate));
}

} // namespace

DemoAnalysisTaps::DemoAnalysisTaps(std::function<double()> clock_ms) : clock_(std::move(clock_ms))
{
    if (!clock_) {
        clock_ = steady_ms;
    }
    origin_ms_ = clock_();
}

std::uint64_t DemoAnalysisTaps::now_frame() const
{
    const double ms = std::max(0.0, clock_() - origin_ms_);
    return static_cast<std::uint64_t>(ms * rate / 1000.0);
}

float DemoAnalysisTaps::frame(engine::AnalysisPoint point, std::size_t track, std::uint64_t n, Filters& f) noexcept
{
    static constexpr std::array<double, 4> transposes{0.0, 5.0, -3.0, 7.0};
    static constexpr std::array<double, 8> bass_line{0.0, 0.0, 12.0, 0.0, 3.0, 3.0, 15.0, 5.0}; // semitones, eighths
    static constexpr std::array<double, 4> chord{220.0, 261.63, 329.63, 392.0};
    const double t = static_cast<double>(n) / rate;
    const double up = std::pow(2.0, transposes[track % transposes.size()] / 12.0);
    constexpr double beat = 0.5; // 120 BPM
    constexpr double eighth = beat / 2.0;

    // The kick: a sine swept from 140 down to 50 Hz on every beat.
    const double tb = std::fmod(t, beat);
    const double kick_cycles = 50.0 * tb + 3.0 * (1.0 - std::exp(-30.0 * tb));
    const double kick = 0.4 * std::exp(-7.0 * tb) * std::sin(two_pi * kick_cycles);

    // The bass: a saw on the eighths, darkened.
    const auto step = static_cast<std::size_t>(t / eighth) % bass_line.size();
    const double te = std::fmod(t, eighth);
    const double bass_hz = 55.0 * up * std::pow(2.0, bass_line[step] / 12.0);
    const double phase = bass_hz * t - std::floor(bass_hz * t);
    const double saw = (2.0 * phase - 1.0) * 0.22 * (0.4 + 0.6 * std::exp(-4.0 * te));
    f.bass_lp += one_pole(900.0) * (static_cast<float>(saw) - f.bass_lp);

    // The pad: a chord of four sines with a slow vibrato.
    double pad = 0.0;
    const double vib = 0.3 * std::sin(two_pi * 0.2 * t);
    for (const double hz : chord) {
        pad += std::sin(two_pi * hz * up * t + vib);
    }
    pad *= 0.035;

    // Hats on the eighths (high-passed noise), a snare on beats 2 and 4.
    const float x = noise(n);
    f.hat_hp += one_pole(6000.0) * (x - f.hat_hp);
    const double hat = 0.18 * std::exp(-45.0 * te) * static_cast<double>(x - f.hat_hp);
    double snare = 0.0;
    if ((static_cast<std::uint64_t>(t / beat) % 2) == 1) {
        snare = 0.22 * static_cast<double>(x) * std::exp(-16.0 * tb) + 0.25 * std::sin(two_pi * 190.0 * tb) * std::exp(-20.0 * tb);
    }

    const auto pre = static_cast<float>(kick + pad + hat + snare) + f.bass_lp;
    switch (point) {
    case engine::AnalysisPoint::track_pre: return pre;
    case engine::AnalysisPoint::track_post:
        // A FILTER at 6 kHz and a DISTORTION, a little quieter.
        f.post_lp += one_pole(6000.0) * (pre - f.post_lp);
        return 0.6f * std::tanh(1.6f * f.post_lp);
    case engine::AnalysisPoint::main: break;
    }
    return 0.8f * std::tanh(pre);
}

engine::AnalysisTapId DemoAnalysisTaps::add(engine::AnalysisPoint point, std::size_t track)
{
    for (auto& tap : taps_) {
        if (tap.id == 0) {
            tap.id = next_id_++;
            tap.point = point;
            tap.track = track;
            tap.start = now_frame();
            tap.made = 0;
            tap.filters = {};
            tap.ring.assign(ring_frames, 0.0f);
            return {tap.id};
        }
    }
    return {};
}

bool DemoAnalysisTaps::drop(engine::AnalysisTapId id)
{
    for (auto& tap : taps_) {
        if (id.valid() && tap.id == id.value) {
            tap.id = 0;
            return true;
        }
    }
    return false;
}

engine::AnalysisRead DemoAnalysisTaps::read(engine::AnalysisTapId id, std::span<float> out)
{
    Tap* tap = nullptr;
    for (auto& t : taps_) {
        if (id.valid() && t.id == id.value) {
            tap = &t;
        }
    }
    if (tap == nullptr) {
        return {};
    }
    const std::uint64_t now = now_frame();
    const std::uint64_t target = now > tap->start ? now - tap->start : 0;
    if (target > tap->made + ring_frames) {
        // Away too long: skip ahead (the analyzer sees a gap and restarts).
        tap->made = target - ring_frames;
        tap->filters = {};
    }
    while (tap->made < target) {
        tap->ring[tap->made % ring_frames] = frame(tap->point, tap->track, tap->start + tap->made, tap->filters);
        ++tap->made;
    }
    const auto count = static_cast<std::size_t>(
        std::min<std::uint64_t>({static_cast<std::uint64_t>(out.size()), ring_frames, tap->made}));
    for (std::size_t i = 0; i < count; ++i) {
        out[i] = tap->ring[(tap->made - count + i) % ring_frames];
    }
    return {static_cast<std::uint32_t>(count), tap->made, rate};
}

} // namespace pun::ui
