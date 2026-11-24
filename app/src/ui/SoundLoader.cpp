#include "SoundLoader.h"

#include <pun/engine/engine.hpp>

#include <juce_events/juce_events.h>

#include <algorithm>
#include <cctype>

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

platform::RecentSounds::LoadDone SoundLoader::deliver(std::size_t track, std::uint32_t serial, engine::SoundSlot into)
{
    // Runs on the RECENT SOUNDS thread: hands the result to the message thread.
    return [self = self_, track, serial, into](const platform::LoadedSound& sound) {
        juce::MessageManager::callAsync([self, track, serial, sound, into] {
            if (*self != nullptr) {
                (*self)->loaded(track, serial, sound, message_now_ms(), into);
            }
        });
    };
}

bool SoundLoader::load_recent(const platform::RecentSound& entry, std::size_t track, double now_ms,
                              engine::SoundSlot into)
{
    if (!attached() || track >= ui::max_tracks) {
        return false;
    }
    if (into == engine::SoundSlot::b) {
        // Into B (issue #83): the track has a sound, so no SOUND IN; the
        // message slot says it.
        if (post_message) {
            post_message("LOADING " + entry.name + " INTO B", ui::MessageKind::info);
        }
        recent_->load(entry, engine_->sample_rate(), deliver(track, ++b_serial_[track], into));
        return true;
    }
    const auto serial = sound_in_.load_started(track, ui::LoadOrigin::recent, entry.name, now_ms);
    recent_->load(entry, engine_->sample_rate(), deliver(track, serial, into));
    return true;
}

bool SoundLoader::load_file(const std::filesystem::path& path, std::size_t track, double now_ms,
                            engine::SoundSlot into)
{
    if (!attached() || track >= ui::max_tracks) {
        return false;
    }
    std::uint32_t serial = 0;
    if (into == engine::SoundSlot::b) {
        if (post_message) {
            post_message("LOADING " + upper(path.filename().string()) + " INTO B", ui::MessageKind::info);
        }
        serial = ++b_serial_[track];
    } else {
        serial = sound_in_.load_started(track, ui::LoadOrigin::file, upper(path.filename().string()), now_ms);
    }
    recent_->load_file(path, engine_->sample_rate(), engine_->tempo_bpm(), engine_->beats_per_bar(),
                       deliver(track, serial, into));
    return true;
}

void SoundLoader::loaded(std::size_t track, std::uint32_t serial, const platform::LoadedSound& sound, double now_ms,
                         engine::SoundSlot into)
{
    if (into == engine::SoundSlot::b) {
        loaded_into_b(track, serial, sound);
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
    info.converted = sound.resampled;
    info.file_rate = sound.file_rate;
    sound_in_.load_done(track, serial, std::move(info), model_.state(), now_ms);
}

} // namespace pun::app

namespace pun::app {

void SoundLoader::loaded_into_b(std::size_t track, std::uint32_t serial, const platform::LoadedSound& sound)
{
    if (engine_ == nullptr || track >= ui::max_tracks || serial != b_serial_[track]) {
        return; // detached, or a newer load into that B since
    }
    if (!sound.ok) {
        if (post_message) {
            post_message("LOAD INTO B FAILED: " + upper(sound.error), ui::MessageKind::failure);
        }
        return;
    }
    // A take keeps a root set by hand (0045), in B as in A.
    (void)platform::expect_reloaded_take(*engine_, library_, sound);
    // B is the loaded sound; the rest of the zone (A, the envelope, the
    // direction...) stays as the track has it.
    engine::SamplerZone zone = model_.track_zone(track).value_or(engine::SamplerZone{});
    sound.apply_to(zone, engine::SoundSlot::b);
    if (!model_.publish_zone(track, zone)) {
        if (post_message) {
            post_message("LOAD INTO B FAILED: NO SUCH TRACK", ui::MessageKind::failure);
        }
        return;
    }
    if (post_message) {
        post_message(sound.name + " LOADED INTO B", ui::MessageKind::info);
    }
}

} // namespace pun::app
