// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/spectrum_taps.hpp>

#include <pun/engine/engine.hpp>

namespace pun::ui {

engine::AnalysisTapId EngineAnalysisTaps::add(engine::AnalysisPoint point, std::size_t track)
{
    return engine_.add_analysis_tap(point, track);
}

bool EngineAnalysisTaps::drop(engine::AnalysisTapId id)
{
    return engine_.drop_analysis_tap(id);
}

engine::AnalysisRead EngineAnalysisTaps::read(engine::AnalysisTapId id, std::span<float> out)
{
    return engine_.read_analysis_tap(id, out);
}

namespace {

// MAIN has no track: one key for it.
std::size_t key_track(engine::AnalysisPoint point, std::size_t track) noexcept
{
    return point == engine::AnalysisPoint::main ? 0 : track;
}

// A poll is due this much after the last: a 60 Hz frame clock (16.7 ms)
// polls every other frame, not every third when a frame comes a little
// early.
constexpr double poll_due_ms = SpectrumTaps::poll_interval_ms - 4.0;

} // namespace

SpectrumTaps::SpectrumTaps(AnalysisTapSource& source, std::size_t points)
    : source_(source), points_(points), buffer_(read_frames, 0.0f)
{
}

SpectrumTaps::~SpectrumTaps()
{
    clear();
}

SpectrumTaps::Entry* SpectrumTaps::entry(engine::AnalysisPoint point, std::size_t track) noexcept
{
    track = key_track(point, track);
    for (auto& e : entries_) {
        if (e.uses > 0 && e.point == point && e.track == track) {
            return &e;
        }
    }
    return nullptr;
}

const SpectrumTaps::Entry* SpectrumTaps::entry(engine::AnalysisPoint point, std::size_t track) const noexcept
{
    return const_cast<SpectrumTaps*>(this)->entry(point, track);
}

bool SpectrumTaps::want(engine::AnalysisPoint point, std::size_t track)
{
    if (Entry* e = entry(point, track)) {
        ++e->uses;
        return true;
    }
    for (auto& e : entries_) {
        if (e.uses == 0) {
            e.point = point;
            e.track = key_track(point, track);
            e.uses = 1;
            e.id = source_.add(point, e.track);
            e.analyzer = std::make_unique<SpectrumAnalyzer>(points_);
            return true;
        }
    }
    return false;
}

void SpectrumTaps::release(Entry& e)
{
    if (e.id.valid()) {
        (void)source_.drop(e.id);
    }
    e.id = {};
    e.uses = 0;
    e.analyzer.reset();
}

void SpectrumTaps::unwant(engine::AnalysisPoint point, std::size_t track)
{
    Entry* e = entry(point, track);
    if (e == nullptr) {
        return;
    }
    if (--e->uses == 0) {
        release(*e);
    }
}

void SpectrumTaps::clear()
{
    for (auto& e : entries_) {
        if (e.uses > 0) {
            release(e);
        }
    }
}

const SpectrumAnalyzer* SpectrumTaps::find(engine::AnalysisPoint point, std::size_t track) const noexcept
{
    const Entry* e = entry(point, track);
    return e != nullptr ? e->analyzer.get() : nullptr;
}

std::size_t SpectrumTaps::wants(engine::AnalysisPoint point, std::size_t track) const noexcept
{
    const Entry* e = entry(point, track);
    return e != nullptr ? e->uses : 0;
}

std::size_t SpectrumTaps::points_wanted() const noexcept
{
    std::size_t n = 0;
    for (const auto& e : entries_) {
        n += e.uses > 0 ? 1 : 0;
    }
    return n;
}

std::size_t SpectrumTaps::taps_held() const noexcept
{
    std::size_t n = 0;
    for (const auto& e : entries_) {
        n += e.uses > 0 && e.id.valid() ? 1 : 0;
    }
    return n;
}

bool SpectrumTaps::poll(double now_ms)
{
    if (polled_ && now_ms - last_poll_ms_ < poll_due_ms) {
        return false;
    }
    polled_ = true;
    last_poll_ms_ = now_ms;
    ++polls_;
    bool changed = false;
    for (auto& e : entries_) {
        if (e.uses == 0) {
            continue;
        }
        if (!e.id.valid()) {
            e.id = source_.add(e.point, e.track); // refused before (a full queue): again
            if (!e.id.valid()) {
                continue;
            }
        }
        const engine::AnalysisRead r = source_.read(e.id, buffer_);
        const std::size_t ran =
            e.analyzer->feed(std::span<const float>(buffer_).first(r.frames), r.end, r.sample_rate, now_ms);
        analyses_ += ran;
        changed |= e.analyzer->advance(now_ms);
    }
    return changed;
}

} // namespace pun::ui
