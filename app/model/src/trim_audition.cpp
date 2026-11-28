// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/trim_audition.hpp>

namespace pun::ui {

std::optional<engine::AuditionRegion> audition_region(const ShapeSound& sound, Handle handle) noexcept
{
    if (!sound.present || !sound.shapeable) {
        return std::nullopt;
    }
    engine::AuditionRegion r;
    switch (handle) {
    case Handle::start:
    case Handle::end:
        r.start = sound.start;
        r.end = sound.end;
        break;
    case Handle::loop_start:
    case Handle::loop_end:
        if (!sound.loop_on) {
            return std::nullopt;
        }
        r.start = sound.loop_start;
        r.end = sound.loop_end;
        r.crossfade = sound.crossfade_ms > 0.0 ? sound.crossfade_ms * 0.001 * sound.rate : 0.0;
        break;
    default: return std::nullopt;
    }
    if (r.end <= r.start) {
        return std::nullopt;
    }
    return r;
}

void TrimAudition::grab(std::size_t track, engine::SoundSlot sound, const engine::AuditionRegion& region) noexcept
{
    wanted_ = Request{track, sound, region, ++grabs_};
}

void TrimAudition::follow(std::int64_t start, std::int64_t end) noexcept
{
    if (wanted_ && end > start) {
        wanted_->region.start = start;
        wanted_->region.end = end;
    }
}

void TrimAudition::release() noexcept
{
    wanted_.reset();
}

bool TrimAudition::in_sync() const noexcept
{
    if (!wanted_ || !sent_) {
        return !wanted_ && !sent_;
    }
    return wanted_->grab == sent_->grab && wanted_->region.start == sent_->region.start &&
           wanted_->region.end == sent_->region.end;
}

bool TrimAudition::apply(AuditionPort& port)
{
    if (in_sync()) {
        return true;
    }
    if (!wanted_) {
        if (port.stop()) {
            sent_.reset();
        }
        return in_sync();
    }
    if (!sent_ || sent_->grab != wanted_->grab) {
        // A newer grab replaces what plays (the engine fades the old one).
        if (port.start(wanted_->track, wanted_->sound, wanted_->region)) {
            sent_ = wanted_;
        }
        return in_sync();
    }
    if (port.move(wanted_->region.start, wanted_->region.end)) {
        sent_ = wanted_;
    }
    return in_sync();
}

std::string hearing_text(bool held, bool playing, bool on_cue)
{
    if (!held || !playing) {
        return {};
    }
    return on_cue ? "HEARING ON CUE" : "HEARING ON MAIN";
}

} // namespace pun::ui
