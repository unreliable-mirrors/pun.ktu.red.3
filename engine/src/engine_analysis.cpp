// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPECTRUM analysis taps (issue #223, ADR 0249, 0261; analysis_tap.hpp):
// the control side (a slot per tap, its ring allocated here) and the audio
// side (the command, and the copies into the rings).

#include <pun/engine/engine.hpp>

namespace pun::engine {

namespace {

// A tap's id: the slot in the low 3 bits, a sequence number above (from
// 1, so never 0): unique for the engine's life.
constexpr std::uint32_t slot_bits = 3;
static_assert((std::size_t{1} << slot_bits) == analysis_tap_capacity);

constexpr std::size_t slot_of(AnalysisTapId id) noexcept
{
    return id.value & ((1u << slot_bits) - 1u);
}

} // namespace

AnalysisTapId Engine::add_analysis_tap(AnalysisPoint point, std::size_t track)
{
    if (point != AnalysisPoint::main && point != AnalysisPoint::track_pre && point != AnalysisPoint::track_post) {
        return {};
    }
    if (point == AnalysisPoint::main) {
        track = 0;
    } else if (track >= track_count_) {
        return {};
    }
    std::size_t slot = 0;
    while (slot < analysis_tap_capacity && analysis_slots_[slot].id != 0) {
        ++slot;
    }
    if (slot == analysis_tap_capacity) {
        return {};
    }
    if (!analysis_rings_[slot]) { // here, never on the audio thread (ADR 0003)
        analysis_rings_[slot] = std::make_unique<AnalysisRing>(analysis_ring_frames);
    }
    const std::uint32_t id = (analysis_next_id_ << slot_bits) | static_cast<std::uint32_t>(slot);
    if (!commands_.try_push(Command::make_analysis_tap(id, static_cast<std::uint8_t>(slot),
                                                       static_cast<std::uint8_t>(point),
                                                       static_cast<std::uint8_t>(track), true))) {
        return {};
    }
    ++analysis_next_id_;
    analysis_slots_[slot] = AnalysisSlot{id, point, static_cast<std::uint8_t>(track)};
    return AnalysisTapId{id};
}

bool Engine::drop_analysis_tap(AnalysisTapId id) noexcept
{
    if (!id.valid()) {
        return false;
    }
    AnalysisSlot& s = analysis_slots_[slot_of(id)];
    if (s.id != id.value) {
        return false;
    }
    if (!commands_.try_push(Command::make_analysis_tap(id.value, static_cast<std::uint8_t>(slot_of(id)),
                                                       static_cast<std::uint8_t>(s.point), s.track, false))) {
        return false;
    }
    s = AnalysisSlot{}; // free at once: a new tap may take the slot (its start follows this stop)
    return true;
}

AnalysisRead Engine::read_analysis_tap(AnalysisTapId id, std::span<float> out) const noexcept
{
    if (!id.valid()) {
        return {};
    }
    const std::size_t slot = slot_of(id);
    if (analysis_slots_[slot].id != id.value || !analysis_rings_[slot]) { // dropped: nothing from here on
        return {};
    }
    return analysis_rings_[slot]->read_latest(id.value, out);
}

std::size_t Engine::analysis_taps_active() const noexcept
{
    std::size_t n = 0;
    for (const AnalysisSlot& s : analysis_slots_) {
        n += s.id != 0 ? 1 : 0;
    }
    return n;
}

void Engine::analysis_tap_command(const AnalysisTapCommand& c) noexcept
{
    if (c.slot >= analysis_tap_capacity) {
        return;
    }
    LiveAnalysisTap& tap = analysis_live_[c.slot];
    const auto count = [this](AnalysisPoint point) -> std::uint32_t& {
        return point == AnalysisPoint::main        ? analysis_main_
               : point == AnalysisPoint::track_pre ? analysis_pre_
                                                   : analysis_post_;
    };
    if (c.on) {
        if (tap.ring != nullptr) { // not reached: the slot's stop comes first
            tap.ring->stop();
            --count(tap.point);
        }
        // The ring was allocated before the command was pushed (the queue
        // makes it visible here); the control side never replaces it.
        AnalysisRing* ring = analysis_rings_[c.slot].get();
        if (ring == nullptr) {
            tap = LiveAnalysisTap{};
            return;
        }
        tap = LiveAnalysisTap{ring, static_cast<AnalysisPoint>(c.point), c.track, c.id};
        ring->start(c.id, sample_rate_);
        ++count(tap.point);
    } else if (tap.ring != nullptr && tap.id == c.id) {
        tap.ring->stop();
        --count(tap.point);
        tap = LiveAnalysisTap{};
    }
}

void Engine::write_analysis_taps(AnalysisPoint point, const float* main_left, const float* main_right,
                                 std::uint32_t frames) noexcept
{
    std::uint64_t written = 0;
    for (const LiveAnalysisTap& tap : analysis_live_) {
        if (tap.ring == nullptr || tap.point != point) {
            continue;
        }
        if (point == AnalysisPoint::main) {
            tap.ring->write(main_left, main_right, frames);
        } else if (tap.track < track_count_) { // a used bus, or a silent one (zeros)
            tap.ring->write(bus(tap.track, 0), bus(tap.track, 1), frames);
        } else {
            continue;
        }
        written += frames;
    }
    // One writer: a plain add, no read-modify-write.
    analysis_frames_written_.store(analysis_frames_written_.load(std::memory_order_relaxed) + written,
                                   std::memory_order_relaxed);
}

} // namespace pun::engine
