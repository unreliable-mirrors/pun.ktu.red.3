// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "FromSet.h"

#include <pun/engine/engine.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>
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
    if (preview_ != nullptr) {
        try {
            preview_->stop(); // issue #449: a preview of it stops
        } catch (...) {
        }
    }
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

// ---------------------------------------------------------------------------
// FromSetPreview (issue #449)

namespace {

constexpr const char* nothing_to_hear = "NOTHING TO HEAR";
constexpr const char* no_audio = "NO AUDIO DEVICE";
constexpr const char* preview_failed = "COULD NOT PLAY IT";

} // namespace

struct FromSetPreview::Job {
    std::atomic<bool> cancel{false};
    std::atomic<bool> done{false};
    engine::PreviewRender result;
    std::thread thread;
};

FromSetPreview::FromSetPreview(engine::Engine& engine, FromSetSource& source) : engine_(engine), source_(source)
{
    source_.preview_ = this;
}

FromSetPreview::~FromSetPreview()
{
    if (source_.preview_ == this) {
        source_.preview_ = nullptr;
    }
    try {
        stop();
    } catch (...) {
    }
    cancel_job();
    reap(true);
}

void FromSetPreview::cancel_job() noexcept
{
    if (job_ == nullptr) {
        return;
    }
    job_->cancel.store(true, std::memory_order_relaxed);
    try {
        old_jobs_.push_back(std::move(job_));
    } catch (...) {
        // No room to keep it: wait for it here (it stops within a block).
        if (job_->thread.joinable()) {
            job_->thread.join();
        }
    }
    job_.reset();
}

void FromSetPreview::reap(bool all)
{
    for (std::size_t i = old_jobs_.size(); i-- > 0;) {
        Job& j = *old_jobs_[i];
        if (all || j.done.load(std::memory_order_acquire)) {
            if (j.thread.joinable()) {
                j.thread.join();
            }
            old_jobs_.erase(old_jobs_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
}

void FromSetPreview::stop()
{
    cancel_job();
    if (phase_ == FromSetPreviewPhase::waiting || phase_ == FromSetPreviewPhase::playing) {
        engine_.stop_preview();
    }
    phase_ = FromSetPreviewPhase::off;
    item_.reset();
    seen_ = false;
}

FromSetPreviewTap FromSetPreview::preview_sound(std::size_t track, engine::SoundSlot slot)
{
    FromSetPreviewItem item;
    item.kind = FromSetPreviewItem::Kind::sound;
    item.track = track;
    item.slot = slot;
    return tap(item);
}

FromSetPreviewTap FromSetPreview::preview_clip(std::size_t track, engine::ClipId clip)
{
    FromSetPreviewItem item;
    item.kind = FromSetPreviewItem::Kind::clip;
    item.track = track;
    item.clip = clip;
    return tap(item);
}

FromSetPreviewTap FromSetPreview::tap(const FromSetPreviewItem& item)
{
    reap(false);
    reason_.clear();
    if (phase_ != FromSetPreviewPhase::off && item_ == item) {
        stop(); // the second tap
        return FromSetPreviewTap::stopped;
    }
    stop(); // one at a time
    const auto refuse = [this](std::string why) {
        reason_ = std::move(why);
        return FromSetPreviewTap::refused;
    };
    const engine::SetState* state = source_.state();
    if (state == nullptr || item.track >= state->tracks.size()) {
        return refuse(nothing_to_hear);
    }
    if (!(engine_.sample_rate() > 0.0)) {
        return refuse(no_audio);
    }
    // What is played, found before the audio is loaded.
    std::optional<engine::ClipContents> clip;
    if (item.kind == FromSetPreviewItem::Kind::clip) {
        const auto it = std::find_if(state->clips.begin(), state->clips.end(),
                                     [&](const engine::SetClip& c) { return c.id == item.clip; });
        if (it == state->clips.end() || item.clip == engine::no_clip) {
            return refuse(nothing_to_hear);
        }
        clip = it->contents;
    }
    if (std::string why = source_.load(item.track); !why.empty()) {
        return refuse(std::move(why));
    }
    state = source_.state();
    const engine::SetTrack track = state->tracks[item.track]; // its samples shared, not copied
    const bool sound = item.kind == FromSetPreviewItem::Kind::sound;
    if (sound ? !engine::has_preview_sound(track, item.slot)
              : !engine::has_preview_sound(track, engine::SoundSlot::a) &&
                    !engine::has_preview_sound(track, engine::SoundSlot::b)) {
        return refuse(nothing_to_hear);
    }
    const engine::SetChannel channel = item.track < state->channels.size() ? state->channels[item.track]
                                                                           : engine::SetChannel{};

    if (++id_ == 0) {
        id_ = 1;
    }
    engine::PreviewSetup setup;
    setup.sample_rate = engine_.sample_rate();
    setup.tempo_bpm = engine_.song_tempo_bpm();
    setup.beats_per_bar = engine_.set_meter();
    setup.quantize = clip && clip->quantize != engine::LaunchQuantize::project ? clip->quantize
                                                                               : engine_.launch_quantize();
    setup.id = id_;
    auto job = std::make_shared<Job>();
    setup.cancel = &job->cancel;
    const engine::SoundSlot slot = item.slot;
    job->thread = std::thread([job, setup, track, channel, clip, sound, slot] {
        try {
            job->result = sound ? engine::render_sound_preview(track, slot, setup)
                                : engine::render_clip_preview(track, channel, *clip, setup);
        } catch (...) {
            job->result = {};
            job->result.error = "failed";
        }
        job->done.store(true, std::memory_order_release);
    });
    job_ = std::move(job);
    item_ = item;
    phase_ = FromSetPreviewPhase::preparing;
    seen_ = false;
    return FromSetPreviewTap::started;
}

void FromSetPreview::update()
{
    reap(false);
    if (phase_ == FromSetPreviewPhase::preparing) {
        if (job_ == nullptr || !job_->done.load(std::memory_order_acquire)) {
            return;
        }
        if (job_->thread.joinable()) {
            job_->thread.join();
        }
        engine::PreviewRender r = std::move(job_->result);
        job_.reset();
        if (r.audio == nullptr) {
            reason_ = r.error.empty() ? nothing_to_hear : preview_failed;
            phase_ = FromSetPreviewPhase::off;
            item_.reset();
            return;
        }
        loop_start_ = r.audio->loop ? r.audio->loop_start : 0;
        beats_ = r.audio->beats;
        if (!engine_.start_preview(std::move(r.audio))) {
            reason_ = no_audio; // the engine's rate changed meanwhile
            phase_ = FromSetPreviewPhase::off;
            item_.reset();
            return;
        }
        phase_ = FromSetPreviewPhase::waiting;
        seen_ = false;
    }
    if (phase_ == FromSetPreviewPhase::waiting || phase_ == FromSetPreviewPhase::playing) {
        const engine::PreviewStatus s = engine_.preview_status();
        if (s.id != id_) {
            return; // not taken yet
        }
        seen_ = true;
        if (s.state == engine::PreviewState::off) {
            phase_ = FromSetPreviewPhase::off; // played to its end (or cut)
            item_.reset();
        } else {
            phase_ = s.state == engine::PreviewState::playing ? FromSetPreviewPhase::playing
                                                              : FromSetPreviewPhase::waiting;
        }
    }
}

std::optional<double> FromSetPreview::clip_beat() const noexcept
{
    if (phase_ != FromSetPreviewPhase::playing || !item_ || item_->kind != FromSetPreviewItem::Kind::clip ||
        beats_ == 0 || loop_start_ <= 0) {
        return std::nullopt;
    }
    const engine::PreviewStatus s = engine_.preview_status();
    if (s.id != id_ || s.state != engine::PreviewState::playing) {
        return std::nullopt;
    }
    const double frames_per_beat = static_cast<double>(loop_start_) / static_cast<double>(beats_);
    return std::fmod(static_cast<double>(s.position) / frames_per_beat, static_cast<double>(beats_));
}

bool FromSetPreview::wait(std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (job_ != nullptr && !job_->done.load(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

} // namespace pun::app
