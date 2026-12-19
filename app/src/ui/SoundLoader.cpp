// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "SoundLoader.h"

#include <pun/engine/engine.hpp>
#include <pun/engine/sound_shape.hpp>

#include <juce_events/juce_events.h>

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace pun::app {

namespace {

std::string upper(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return s;
}

double message_now_ms()
{
    return juce::Time::getMillisecondCounterHiRes();
}

} // namespace

SoundLoader::SoundLoader(ui::ViewModel& model, ui::SoundIn& sound_in)
    : model_(model), sound_in_(sound_in), self_(std::make_shared<SoundLoader*>(this))
{
}

SoundLoader::~SoundLoader()
{
    *self_ = nullptr; // results still on their way are dropped
}

void SoundLoader::attach(engine::Engine& engine, platform::TakeLibrary* library, platform::RecentSounds* recent)
{
    engine_ = &engine;
    library_ = library;
    recent_ = recent;
}

void SoundLoader::detach()
{
    engine_ = nullptr;
    library_ = nullptr;
    recent_ = nullptr;
}

platform::RecentSounds::LoadDone SoundLoader::deliver(std::size_t track, std::uint32_t serial, engine::SoundSlot into,
                                                      bool keep_zone)
{
    // Runs on the RECENT SOUNDS thread: hands the result to the message thread.
    return [self = self_, track, serial, into, keep_zone](const platform::LoadedSound& sound) {
        juce::MessageManager::callAsync([self, track, serial, sound, into, keep_zone] {
            if (*self != nullptr) {
                (*self)->loaded(track, serial, sound, message_now_ms(), into, keep_zone);
            }
        });
    };
}

namespace {

// Into B (issue #83), or into A over the track's sound (issue #102): the
// rest of the zone stays, SOUND IN does not show.
bool into_zone(engine::SoundSlot into, bool keep_zone) noexcept
{
    return into == engine::SoundSlot::b || keep_zone;
}

std::string_view slot_name(engine::SoundSlot into) noexcept
{
    return into == engine::SoundSlot::b ? "B" : "A";
}

} // namespace

bool SoundLoader::load_recent(const platform::RecentSound& entry, std::size_t track, double now_ms,
                              engine::SoundSlot into, bool keep_zone)
{
    if (!attached() || track >= ui::max_tracks) {
        return false;
    }
    if (into_zone(into, keep_zone)) {
        // The track has a sound, so no SOUND IN; the message slot says it.
        if (post_message) {
            post_message("LOADING " + entry.name + " INTO " + std::string(slot_name(into)), ui::MessageKind::info);
        }
        recent_->load(entry, engine_->sample_rate(), deliver(track, ++zone_serial_[slot_of(into)][track], into, true));
        return true;
    }
    const auto serial = sound_in_.load_started(track, ui::LoadOrigin::recent, entry.name, now_ms);
    recent_->load(entry, engine_->sample_rate(), deliver(track, serial, into, false));
    return true;
}

bool SoundLoader::load_file(const std::filesystem::path& path, std::size_t track, double now_ms,
                            engine::SoundSlot into, bool keep_zone)
{
    if (!attached() || track >= ui::max_tracks) {
        return false;
    }
    std::uint32_t serial = 0;
    const bool zone = into_zone(into, keep_zone);
    if (zone) {
        if (post_message) {
            post_message("LOADING " + upper(path.filename().string()) + " INTO " + std::string(slot_name(into)),
                         ui::MessageKind::info);
        }
        serial = ++zone_serial_[slot_of(into)][track];
    } else {
        serial = sound_in_.load_started(track, ui::LoadOrigin::file, upper(path.filename().string()), now_ms);
    }
    recent_->load_file(path, engine_->sample_rate(), engine_->tempo_bpm(), engine_->beats_per_bar(),
                       deliver(track, serial, into, zone));
    return true;
}

void SoundLoader::loaded(std::size_t track, std::uint32_t serial, const platform::LoadedSound& sound, double now_ms,
                         engine::SoundSlot into, bool keep_zone)
{
    if (into_zone(into, keep_zone)) {
        loaded_into_zone(track, serial, sound, into);
        return;
    }
    if (engine_ == nullptr || !sound_in_.current(track, serial)) {
        return; // detached, or a newer load or a take on that track since
    }
    const bool had_sound = model_.state().tracks[track].has_sound;
    if (!sound.ok) {
        // The track keeps its sound (0041); the error is the red line.
        const std::string error = "LOAD FAILED: " + upper(sound.error);
        sound_in_.load_failed(track, serial, error, now_ms);
        if (had_sound && post_message) {
            post_message(error, ui::MessageKind::failure);
        }
        return;
    }
    // A take keeps a root set by hand and stays linked to its sidecar (0045).
    (void)platform::expect_reloaded_take(*engine_, library_, sound);
    auto snapshot = std::make_unique<engine::ProjectSnapshot>();
    snapshot->master_gain = engine_->master_gain(); // a sound never moves the master
    sound.apply_to(snapshot->zone);
    if (!model_.publish_sound(track, std::move(snapshot))) {
        sound_in_.load_failed(track, serial, "LOAD FAILED: NO SUCH TRACK", now_ms);
        return;
    }
    ui::LoadInfo info;
    info.origin = sound.origin == platform::SoundOrigin::file ? ui::LoadOrigin::file : ui::LoadOrigin::recent;
    info.name = sound.name;
    info.format = sound.format;
    info.bits = sound.bits;
    info.seconds = sound.shape.seconds;
    info.bars = sound.shape.bars;
    info.mode = sound.shape.mode; // a RECENT SOUNDS pick may come back with a shape of its own (0045, 0148)
    info.speed = sound.shape.speed;
    info.converted = sound.resampled;
    info.file_rate = sound.file_rate;
    sound_in_.load_done(track, serial, std::move(info), model_.state(), now_ms);
}

} // namespace pun::app

namespace pun::app {

void SoundLoader::loaded_into_zone(std::size_t track, std::uint32_t serial, const platform::LoadedSound& sound,
                                   engine::SoundSlot into)
{
    if (engine_ == nullptr || track >= ui::max_tracks || serial != zone_serial_[slot_of(into)][track]) {
        return; // detached, or a newer load into that sound since
    }
    const std::string slot(slot_name(into));
    if (!sound.ok) {
        if (post_message) {
            post_message("LOAD INTO " + slot + " FAILED: " + upper(sound.error), ui::MessageKind::failure);
        }
        return;
    }
    // A take keeps a root set by hand (0045), in B as in A.
    (void)platform::expect_reloaded_take(*engine_, library_, sound);
    // The loaded sound goes into its slot; the rest of the zone (the other
    // sound, the envelope, the direction...) stays as the track has it. A new
    // A keeps the old A's time mode, playing the sound as loaded (ADR 0127).
    engine::SamplerZone zone = model_.track_zone(track).value_or(engine::SamplerZone{});
    const bool had_a = zone.source != nullptr;
    const engine::TimeMode mode = zone.shape.mode;
    sound.apply_to(zone, into);
    if (into == engine::SoundSlot::a && had_a && zone.source != nullptr && zone.shape.mode != mode) {
        zone.shape = engine::in_time_mode(*zone.source, zone.shape, mode);
    }
    // Issue #456: a step when it lands, "LOAD 03 B".
    ui::SetHistory::Transaction step(model_.history(), ui::sound_undo_label("LOAD", track, into),
                                     ui::UndoScope::of_track(track));
    if (!model_.publish_zone(track, zone)) {
        if (post_message) {
            post_message("LOAD INTO " + slot + " FAILED: NO SUCH TRACK", ui::MessageKind::failure);
        }
        return;
    }
    if (post_message) {
        post_message(sound.name + " LOADED INTO " + slot, ui::MessageKind::info);
    }
}

} // namespace pun::app
