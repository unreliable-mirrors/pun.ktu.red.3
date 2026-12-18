// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "FromSet.h"

#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <utility>

namespace pun::app {

std::string FromSetSource::open(const std::filesystem::path& path)
{
    close();
    auto read = platform::SetFile::read_outline(path);
    if (!read) {
        return read.reason;
    }
    std::vector<std::array<ui::FromSetAudio, 2>> audio(read.audio.size());
    for (std::size_t t = 0; t < read.audio.size(); ++t) {
        for (std::size_t s = 0; s < 2; ++s) {
            const auto& a = read.audio[t][s];
            audio[t][s] = {a.sample, a.frames, a.sample_rate, a.zones};
        }
    }
    path_ = path;
    const auto stem = path.stem().u8string();
    outline_ = ui::from_set_outline(std::string(reinterpret_cast<const char*>(stem.data()), stem.size()), *read.state,
                                    audio);
    state_ = std::move(read.state);
    migrated_ = read.migrated;
    loaded_.assign(ui::max_tracks, false);
    return {};
}

void FromSetSource::close() noexcept
{
    path_.clear();
    state_.reset();
    outline_ = {};
    migrated_ = {};
    loaded_.clear();
}

bool FromSetSource::loaded(std::size_t track) const noexcept
{
    return track < loaded_.size() && loaded_[track];
}

const engine::SetTrack* FromSetSource::track(std::size_t track) const noexcept
{
    if (!state_ || track >= state_->tracks.size()) {
        return nullptr;
    }
    return &state_->tracks[track];
}

std::string FromSetSource::load(std::size_t track)
{
    if (!state_ || track >= ui::max_tracks) {
        return std::string(platform::set_reason::not_found);
    }
    if (loaded(track)) {
        return {};
    }
    auto read = platform::SetFile::read_tracks(path_, {track});
    if (!read) {
        return read.reason;
    }
    // Only the track's sounds are taken: the rest stays as opened.
    if (track < read.state->tracks.size()) {
        if (state_->tracks.size() <= track) {
            state_->tracks.resize(track + 1);
        }
        state_->tracks[track] = std::move(read.state->tracks[track]);
    }
    loaded_[track] = true;
    return {};
}

FromSetSource::Copy FromSetSource::copy(ui::ViewModel& model, ui::TrackList& row, const ui::FromSetRequest& request)
{
    Copy c;
    if (!state_) {
        c.result.refusal = ui::FromSetRefusal::no_source;
        return c;
    }
    if (ui::from_set_needs_audio(request.part)) {
        c.reason = load(request.source_track);
        if (!c.reason.empty()) {
            c.result.refusal = ui::FromSetRefusal::no_source;
            return c;
        }
    }
    c.result = ui::copy_from_set(model, row, *state_, request);
    return c;
}

} // namespace pun::app
