// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// FROM SET (issue #448, ADR 0471): another set opened read-only, for
// browsing and copying from (ui::copy_from_set, pun/ui/from_set.hpp). The
// FROM SET panel (#450) and the preview (#449) hold one FromSetSource.
//
// - open(): set.json only (SetFile::read_outline): the outline the panel
//   shows, no audio decoded. The file is opened read-only, never written.
// - load(): a track's audio, decoded on demand (SetFile::read_tracks: that
//   track's samples only) and kept until close(): for a preview of its
//   sound or clips, or a copy. Off the audio thread (decoding allocates
//   and reads the file, as LOAD does); the message thread is fine for a
//   track's few samples, a loader thread for a big keymap.
// - copy(): loads what the part needs, then ui::copy_from_set.
// - close(): lets go of the outline and every sample loaded (the panel
//   closing, ADR 0471 item 7) and stops its preview (FromSetPreview, below).
//   Samples a copy put in this set stay there.
//
// Not thread-safe: one thread at a time.

#include <pun/engine/preview.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/from_set.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pun::engine {
class Engine;
} // namespace pun::engine

namespace pun::ui {
class ViewModel;
class TrackList;
} // namespace pun::ui

namespace pun::app {

class FromSetPreview;

class FromSetSource {
public:
    // Opens `path`; empty on success, else the reason (SetFile's: SET NOT
    // FOUND, NOT A ZIP, MADE BY A NEWER VERSION, ...). Closes what was open.
    std::string open(const std::filesystem::path& path);
    void close() noexcept;

    [[nodiscard]] bool is_open() const noexcept { return state_.has_value(); }
    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }
    [[nodiscard]] const ui::FromSetOutline& outline() const noexcept { return outline_; }
    // The other set as read: without audio, except the tracks loaded.
    [[nodiscard]] const engine::SetState* state() const noexcept { return state_ ? &*state_ : nullptr; }
    // An older set's sends moved into slots on read (issue #222), as opening it would.
    [[nodiscard]] const platform::LegacyMigration& migrated() const noexcept { return migrated_; }

    // `track`'s audio (the other set's engine track) decoded and kept; empty
    // on success (or loaded already), else the reason (A SAMPLE IS MISSING /
    // DAMAGED, the file gone since open: SET NOT FOUND).
    std::string load(std::size_t track);
    [[nodiscard]] bool loaded(std::size_t track) const noexcept;
    // Its sound as read, with its audio once loaded (the preview's).
    [[nodiscard]] const engine::SetTrack* track(std::size_t track) const noexcept;

    // A copy into this set: the track's audio loaded first when the part
    // needs it. A failed load refuses it (`reason` says why; nothing changed).
    struct Copy {
        ui::FromSetResult result;
        std::string reason; // a load's failure, "" otherwise
    };
    Copy copy(ui::ViewModel& model, ui::TrackList& row, const ui::FromSetRequest& request);

private:
    friend class FromSetPreview;
    std::filesystem::path path_;
    std::optional<engine::SetState> state_;
    ui::FromSetOutline outline_;
    platform::LegacyMigration migrated_;
    std::vector<bool> loaded_;
    FromSetPreview* preview_ = nullptr; // stopped by close()
};

// FROM SET's preview (issue #449; ADR 0471 item 5, 0474 items 3 and 4, 0475
// as built): a tap on a sound or a clip of the other set hears it before it
// is copied. The panel (#450) holds one beside its FromSetSource.
//
// - preview_sound(track, slot): the sound (A or B) with its track's SHAPE,
//   one note at C3 (engine/preview.hpp: held for the sound's length, then
//   its release), played once, at once.
// - preview_clip(track, clip): the clip (by its id in the other set) looped
//   with its track's sound, SHAPE, Level, Pan, VARI and MIDI FX (not its
//   TRACK FX or COMP), at this set's tempo and meter. While this set plays
//   it starts at the clip's launch quantize (its own, else this set's), as
//   launching it would; while stopped, at once, the transport left stopped.
//   It loops until stopped.
// - One preview at a time: a tap on another item replaces it (the one
//   playing fades out over 5 ms); a tap on the item that is preparing,
//   waiting or playing stops it (a toggle). stop() stops it; so does the
//   source's close() (the panel closing, another set opened).
// - The track's audio is loaded on the first tap (FromSetSource::load, on
//   this thread, as LOAD does), then rendered on a worker thread of its own
//   (an engine of its own: engine::render_sound_preview /
//   render_clip_preview) and handed to the live engine (Engine::
//   start_preview), which plays it through the cue path: CUE when it is
//   live, else MAIN after the LIMIT. A newer tap cancels a render under way.
// - update() once per frame: hands a finished render over, and finds a
//   preview that ended (a sound played to its end) so phase() goes off.
//
// What the panel reads: item() (the item tapped, while not off: the sound's
// play mark, the clip's), phase(), and clip_beat() (the clip's playhead in
// beats, while it plays).
//
// Message thread (one thread), except the worker.
enum class FromSetPreviewPhase : std::uint8_t {
    off,       // nothing tapped, stopped, or done
    preparing, // its audio loading / rendering
    waiting,   // handed to the engine, waiting for its quantize point (or the next block)
    playing,
};

struct FromSetPreviewItem {
    enum class Kind : std::uint8_t { sound, clip };
    Kind kind = Kind::sound;
    std::size_t track = 0;                           // the other set's engine track
    engine::SoundSlot slot = engine::SoundSlot::a;   // a sound's
    engine::ClipId clip = engine::no_clip;           // a clip's (the other set's id)
    friend bool operator==(const FromSetPreviewItem&, const FromSetPreviewItem&) = default;
};

// What a tap did.
enum class FromSetPreviewTap : std::uint8_t {
    started, // preparing it now
    stopped, // it was the one preparing or playing: stopped
    refused, // nothing to hear (no source, no such track, sound or clip; the engine not prepared); reason() says why
};

class FromSetPreview {
public:
    FromSetPreview(engine::Engine& engine, FromSetSource& source);
    ~FromSetPreview(); // stops; cancels a render and waits for its thread
    FromSetPreview(const FromSetPreview&) = delete;
    FromSetPreview& operator=(const FromSetPreview&) = delete;

    FromSetPreviewTap preview_sound(std::size_t track, engine::SoundSlot slot);
    FromSetPreviewTap preview_clip(std::size_t track, engine::ClipId clip);
    void stop();
    void update();

    [[nodiscard]] FromSetPreviewPhase phase() const noexcept { return phase_; }
    [[nodiscard]] const std::optional<FromSetPreviewItem>& item() const noexcept { return item_; }
    [[nodiscard]] bool playing(const FromSetPreviewItem& item) const noexcept
    {
        return phase_ != FromSetPreviewPhase::off && item_ == item;
    }
    // A clip playing: beats into it (0 up to its length), else none.
    [[nodiscard]] std::optional<double> clip_beat() const noexcept;
    // Why the last tap was refused, or its render failed ("" otherwise): a
    // load's reason (A SAMPLE IS MISSING ...), NOTHING TO HEAR, NO AUDIO DEVICE.
    [[nodiscard]] const std::string& reason() const noexcept { return reason_; }

    // Tests: waits up to `timeout` for the render under way; true when none is.
    bool wait(std::chrono::milliseconds timeout);

private:
    struct Job;
    FromSetPreviewTap tap(const FromSetPreviewItem& item);
    void cancel_job() noexcept;
    void reap(bool all);

    engine::Engine& engine_;
    FromSetSource& source_;
    FromSetPreviewPhase phase_ = FromSetPreviewPhase::off;
    std::optional<FromSetPreviewItem> item_;
    std::uint32_t id_ = 0;     // the preview's (PreviewAudio::id); 0: none
    bool seen_ = false;        // the engine reported it
    std::shared_ptr<Job> job_; // the render under way
    std::vector<std::shared_ptr<Job>> old_jobs_; // cancelled, their threads to join
    std::int64_t loop_start_ = 0; // the clip's: frames of one pass
    std::uint32_t beats_ = 0;
    std::string reason_;
};

} // namespace pun::app
