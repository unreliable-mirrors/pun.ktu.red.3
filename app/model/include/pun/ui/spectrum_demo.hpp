// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Debug (--demo-spectrum, issue #225): the SPECTRUM's taps fed with a made-up
// mix instead of the engine's, so the views show something that looks like
// music with no audio device and no sound loaded (snapshots, frame timing).
//
// - DemoAnalysisTaps: an AnalysisTapSource whose taps run in real time on a
//   clock (steady_clock by default; tests give their own): each read
//   generates the frames since the last, up to the latest 8192, at 48 kHz.
//   A track's PRE is a short loop at 120 BPM: a kick, a saw bass, a pad
//   chord, hats and a snare; its POST the same through a gentle low-pass and
//   a soft clip, a little quieter (a FILTER and a DISTORTION); MAIN their
//   sum. Each track a few semitones apart.
// - AnalysisTapSwitch: the source the view model's taps go through, the
//   engine's or the demo's (switched before any tap is wanted).
//
// The full cost of the analysis still runs (the FFT, the smoothing): only
// the frames are made up.

#include <pun/ui/spectrum_taps.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace pun::ui {

class DemoAnalysisTaps final : public AnalysisTapSource {
public:
    static constexpr double rate = 48000.0;

    // `clock_ms`: the time in ms (empty: steady_clock).
    explicit DemoAnalysisTaps(std::function<double()> clock_ms = {});

    engine::AnalysisTapId add(engine::AnalysisPoint point, std::size_t track) override;
    bool drop(engine::AnalysisTapId id) override;
    engine::AnalysisRead read(engine::AnalysisTapId id, std::span<float> out) override;

    // One frame of a point's signal at frame `n` of the demo's clock (tests).
    // `state` carries the filters from one frame to the next.
    struct Filters {
        float bass_lp = 0.0f;
        float post_lp = 0.0f;
        float hat_hp = 0.0f;
    };
    [[nodiscard]] static float frame(engine::AnalysisPoint point, std::size_t track, std::uint64_t n, Filters& state) noexcept;

private:
    struct Tap {
        std::uint32_t id = 0; // 0: free
        engine::AnalysisPoint point = engine::AnalysisPoint::main;
        std::size_t track = 0;
        std::uint64_t start = 0;  // the demo frame the tap started at
        std::uint64_t made = 0;   // frames made (the tap's count)
        Filters filters;
        std::vector<float> ring; // the last frames made, ring_frames
    };
    static constexpr std::size_t ring_frames = SpectrumTaps::read_frames;
    [[nodiscard]] std::uint64_t now_frame() const;

    std::function<double()> clock_;
    double origin_ms_ = 0.0;
    std::array<Tap, engine::analysis_tap_capacity> taps_{};
    std::uint32_t next_id_ = 1;
};

// The view model's taps go through this: the engine's, or another source
// (the demo) once use() points it there. Switch before any tap is wanted
// (a tap added through one source is dropped through the same one only).
class AnalysisTapSwitch final : public AnalysisTapSource {
public:
    explicit AnalysisTapSwitch(AnalysisTapSource& primary) noexcept : primary_(primary) {}
    void use(AnalysisTapSource* other) noexcept { other_ = other; }
    [[nodiscard]] bool switched() const noexcept { return other_ != nullptr; }

    engine::AnalysisTapId add(engine::AnalysisPoint point, std::size_t track) override { return source().add(point, track); }
    bool drop(engine::AnalysisTapId id) override { return source().drop(id); }
    engine::AnalysisRead read(engine::AnalysisTapId id, std::span<float> out) override { return source().read(id, out); }

private:
    AnalysisTapSource& source() noexcept { return other_ != nullptr ? *other_ : primary_; }
    AnalysisTapSource& primary_;
    AnalysisTapSource* other_ = nullptr;
};

} // namespace pun::ui
