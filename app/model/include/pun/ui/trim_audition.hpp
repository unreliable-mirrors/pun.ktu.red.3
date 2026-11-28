// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SHAPE's trim audition (issue #106, ADR 0130, 0133): while a wave marker is
// held, its region loops through the engine's audition voice (Engine::
// start_audition, move_audition, stop_audition), so the trim is heard.
//
// - S or E held: S..E of that strip's sound (A or B), a raw wrap.
// - A loop marker held: the loop region, with the zone loop's X-Fade
//   (ZoneLoop::crossfade_ms x 0.001 x the source's rate, in its frames).
// - The envelope's handles and MIDI CC handle moves do not audition.
//
// TrimAudition is what SHAPE wants heard (grab, follow, release) and what
// the engine was last given; apply() closes the gap once per frame (a start,
// a move or a stop; a push refused because a queue is full is tried again
// at the next apply). The view model owns one (ViewModel::trim_audition).
//
// Message thread.

#include <pun/engine/audition.hpp>
#include <pun/engine/sample.hpp>
#include <pun/ui/shape.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace pun::ui {

// The region a held handle auditions: S / E -> S..E (no X-Fade), the loop's
// start / end -> the loop region with its X-Fade. nullopt for the envelope's
// handles, none, a sound without a source (its markers do not move) or an
// empty region.
[[nodiscard]] std::optional<engine::AuditionRegion> audition_region(const ShapeSound& sound, Handle handle) noexcept;

// What apply() pushes to (the engine, through the view model; tests fake it).
class AuditionPort {
public:
    virtual ~AuditionPort() = default;
    virtual bool start(std::size_t track, engine::SoundSlot sound, const engine::AuditionRegion& region) = 0;
    virtual bool move(std::int64_t start, std::int64_t end) = 0;
    virtual bool stop() = 0;
};

class TrimAudition {
public:
    struct Request {
        std::size_t track = 0;
        engine::SoundSlot sound = engine::SoundSlot::a;
        engine::AuditionRegion region;
        std::uint64_t grab = 0; // which grab (a new grab starts again from its start)
    };

    // A marker grabbed: its region should play.
    void grab(std::size_t track, engine::SoundSlot sound, const engine::AuditionRegion& region) noexcept;
    // The held marker moved: the region (start, end; the X-Fade stays).
    void follow(std::int64_t start, std::int64_t end) noexcept;
    // Let go (released, cancelled, the track changed, SHAPE hidden).
    void release() noexcept;

    // Once per frame: one push (start, move or stop) towards what is
    // wanted; one refused (a full queue) is tried again next time. True
    // when the engine has what is wanted afterwards.
    bool apply(AuditionPort& port);

    [[nodiscard]] bool held() const noexcept { return wanted_.has_value(); }
    [[nodiscard]] const std::optional<Request>& wanted() const noexcept { return wanted_; }
    // What the engine was last given (nullopt: stopped, or never started).
    [[nodiscard]] const std::optional<Request>& sent() const noexcept { return sent_; }
    [[nodiscard]] bool in_sync() const noexcept;

private:
    std::optional<Request> wanted_;
    std::optional<Request> sent_;
    std::uint64_t grabs_ = 0;
};

// The SNAP box line while auditioning (ADR 0130): "HEARING ON CUE" or
// "HEARING ON MAIN" once the engine plays it (`playing`, `on_cue`: as of its
// last block); empty otherwise.
[[nodiscard]] std::string hearing_text(bool held, bool playing, bool on_cue);

} // namespace pun::ui
