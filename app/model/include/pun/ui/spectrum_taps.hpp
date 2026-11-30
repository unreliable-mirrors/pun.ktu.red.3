// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The SPECTRUM's taps (issue #224, ADR 0249, 0261, 0262): the engine's
// analysis taps the views want, each with its SpectrumAnalyzer, read and
// analysed about 30 times a second.
//
// A view asks for a point (want) while it shows it and lets go (unwant)
// when it stops; two views on one point share one tap (counted): TRACK FX's
// POST, the EQ picture behind it and a MASTER overlay of the same track read
// one analyzer. At most 8 points at once, the engine's limit (0255 uses up
// to 7). A tap moves (the selected track changed) as unwant + want: its
// engine tap is dropped and a new one added.
//
// The view model owns one (ViewModel::spectrum()) over the engine and polls
// it in update(); the analysis runs there, on the message thread (its cost
// is in ADR 0262). Views read find(point, track) and draw its levels()
// and peaks(), or level_at(x) for their width.

#include <pun/engine/analysis_tap.hpp>
#include <pun/ui/spectrum.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace pun::engine {
class Engine;
}

namespace pun::ui {

// The engine side of the taps (an interface, so tests can fake it).
class AnalysisTapSource {
public:
    virtual ~AnalysisTapSource() = default;
    virtual engine::AnalysisTapId add(engine::AnalysisPoint point, std::size_t track) = 0;
    virtual bool drop(engine::AnalysisTapId id) = 0;
    virtual engine::AnalysisRead read(engine::AnalysisTapId id, std::span<float> out) = 0;
};

// The engine's taps (Engine::add_analysis_tap and its two others; the
// control thread, here the message thread).
class EngineAnalysisTaps final : public AnalysisTapSource {
public:
    explicit EngineAnalysisTaps(engine::Engine& engine) noexcept : engine_(engine) {}
    engine::AnalysisTapId add(engine::AnalysisPoint point, std::size_t track) override;
    bool drop(engine::AnalysisTapId id) override;
    engine::AnalysisRead read(engine::AnalysisTapId id, std::span<float> out) override;

private:
    engine::Engine& engine_;
};

class SpectrumTaps {
public:
    static constexpr std::size_t capacity = engine::analysis_tap_capacity;
    // Each poll reads the latest 8192 frames (about 170 ms at 48 kHz): a
    // poll that comes late still finds a whole 4096-frame window.
    static constexpr std::size_t read_frames = 8192;
    static constexpr double poll_interval_ms = 1000.0 / spectrum_updates_per_second;

    explicit SpectrumTaps(AnalysisTapSource& source, std::size_t points = spectrum_default_points);
    ~SpectrumTaps(); // drops every tap it holds
    SpectrumTaps(const SpectrumTaps&) = delete;
    SpectrumTaps& operator=(const SpectrumTaps&) = delete;

    // A view wants `point` (`track` for PRE / POST; ignored for MAIN):
    // counted, so the point stays until every want has its unwant. Adds the
    // engine tap at once (or, if the engine refused it, at the next poll).
    // False when 8 other points are wanted already (nothing changes).
    bool want(engine::AnalysisPoint point, std::size_t track = 0);
    // One want less; the last one drops the engine tap and the analyzer.
    // Nothing for a point not wanted.
    void unwant(engine::AnalysisPoint point, std::size_t track = 0);
    // Every want gone, every tap dropped.
    void clear();

    // The point's analyzer while it is wanted (else nullptr). It stays at
    // the same address until the point's last unwant.
    [[nodiscard]] const SpectrumAnalyzer* find(engine::AnalysisPoint point, std::size_t track = 0) const noexcept;
    [[nodiscard]] std::size_t wants(engine::AnalysisPoint point, std::size_t track = 0) const noexcept;
    [[nodiscard]] std::size_t points_wanted() const noexcept;
    // Engine taps held (a want whose add the engine refused has none yet).
    [[nodiscard]] std::size_t taps_held() const noexcept;

    // Due about 30 times a second: `now_ms` 29 ms or more after the last
    // poll that ran (the first always runs). Then every tap is read, fed
    // and its ballistics moved on to `now_ms`. True when a display changed.
    bool poll(double now_ms);
    // Counters: polls that ran, analyses run over all taps.
    [[nodiscard]] std::uint64_t polls() const noexcept { return polls_; }
    [[nodiscard]] std::uint64_t analyses() const noexcept { return analyses_; }

private:
    struct Entry {
        engine::AnalysisPoint point = engine::AnalysisPoint::main;
        std::size_t track = 0;
        std::size_t uses = 0; // 0: free
        engine::AnalysisTapId id;
        std::unique_ptr<SpectrumAnalyzer> analyzer;
    };
    Entry* entry(engine::AnalysisPoint point, std::size_t track) noexcept;
    const Entry* entry(engine::AnalysisPoint point, std::size_t track) const noexcept;
    void release(Entry& e);

    AnalysisTapSource& source_;
    std::size_t points_;
    std::array<Entry, capacity> entries_{};
    std::vector<float> buffer_;
    double last_poll_ms_ = -1.0;
    bool polled_ = false;
    std::uint64_t polls_ = 0;
    std::uint64_t analyses_ = 0;
};

} // namespace pun::ui
