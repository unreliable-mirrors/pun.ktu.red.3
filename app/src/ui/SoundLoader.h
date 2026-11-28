// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SOUND IN's loads (issue #81; ADR 0040, 0041, 0045): a RECENT SOUNDS pick,
// OPEN FILE... or a dropped file, into an engine track.
//
// - The file is read and converted on the RECENT SOUNDS thread (never the
//   message thread, never the audio thread); the result comes back to the
//   message thread through callAsync.
// - There, a reloaded take is announced to the engine and linked to its
//   library entry (expect_reloaded_take: a root by hand survives, ADR 0045),
//   and the sound becomes the track's instrument with the shape and root it
//   was loaded with (ViewModel::publish_sound; the master gain unchanged).
//   The engine shapes it and detects its key, as for a fresh take.
// - The track's SOUND IN goes LOADING, then ANALYZING... (or, refused, the
//   red line with the track unchanged). A newer load or take on the same
//   track makes an older load stale: it is dropped.

#include <pun/platform/recent_sounds.hpp>
#include <pun/platform/sound_file.hpp>
#include <pun/platform/take_library.hpp>
#include <pun/ui/sound_in.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace pun::app {

class SoundLoader {
public:
    SoundLoader(ui::ViewModel& model, ui::SoundIn& sound_in);
    ~SoundLoader();

    SoundLoader(const SoundLoader&) = delete;
    SoundLoader& operator=(const SoundLoader&) = delete;

    // Not owned; detach() before they go.
    void attach(engine::Engine& engine, platform::TakeLibrary* library, platform::RecentSounds* recent);
    void detach();
    [[nodiscard]] bool attached() const noexcept { return engine_ != nullptr && recent_ != nullptr; }

    // Message thread. False (nothing done) when not attached. Into B (issue
    // #83, LOAD INTO B): the sound becomes the track's B, the rest of its
    // zone (A included) as it was; SOUND IN does not show (the track has a
    // sound), the message slot says it. Into A with `keep_zone` (issue #102,
    // SHAPE's LOAD INTO A): the same for A over the track's sound; B, the
    // envelope, the filter... stay, and the new A keeps the old A's time
    // mode. Into A without it: a new sound for the track (SOUND IN).
    bool load_recent(const platform::RecentSound& entry, std::size_t track, double now_ms,
                     engine::SoundSlot into = engine::SoundSlot::a, bool keep_zone = false);
    bool load_file(const std::filesystem::path& path, std::size_t track, double now_ms,
                   engine::SoundSlot into = engine::SoundSlot::a, bool keep_zone = false);

    // Message thread: a load's result (from callAsync; tests may call it).
    void loaded(std::size_t track, std::uint32_t serial, const platform::LoadedSound& sound, double now_ms,
                engine::SoundSlot into = engine::SoundSlot::a, bool keep_zone = false);

    // A failed load on a track that has a sound (its SHAPE shows, not the
    // red line): the top bar's message slot.
    std::function<void(const std::string& text, ui::MessageKind kind)> post_message;

private:
    [[nodiscard]] platform::RecentSounds::LoadDone deliver(std::size_t track, std::uint32_t serial, engine::SoundSlot into,
                                                           bool keep_zone);
    void loaded_into_zone(std::size_t track, std::uint32_t serial, const platform::LoadedSound& sound,
                          engine::SoundSlot into);
    static constexpr std::size_t slot_of(engine::SoundSlot s) noexcept { return s == engine::SoundSlot::b ? 1 : 0; }

    ui::ViewModel& model_;
    ui::SoundIn& sound_in_;
    engine::Engine* engine_ = nullptr;
    platform::TakeLibrary* library_ = nullptr;
    platform::RecentSounds* recent_ = nullptr;
    std::shared_ptr<SoundLoader*> self_; // callAsync's way back: null once destroyed
    // The newest load into each track's A (over its sound) and B.
    std::array<std::array<std::uint32_t, ui::max_tracks>, 2> zone_serial_{};
};

} // namespace pun::app
