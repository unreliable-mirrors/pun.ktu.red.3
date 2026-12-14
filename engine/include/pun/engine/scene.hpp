// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The scene model (issue #58, ADR 0004, 0074): a row of the session grid.
// A scene has a name, one slot per track (a clip id, or empty), a length
// (in beats, ADR 0323, or AUTO: the longest clip in its slots) and a launch
// quantize. Launching a scene (#59) builds on this. Scenes have no follow
// action (ADR 0170: THEN, GO TO and repeat went; the SONG CHAIN is the one
// follow mechanism): a scene launched by hand plays until something else
// is launched.
//
// Like a clip (clip.hpp), a Scene is immutable: an edit builds new
// SceneContents (a plain value) and the SceneStore turns it into a new
// Scene version and publishes it (scene_store.hpp). Slots hold clip ids,
// never clips: a slot follows its clip's versions, and copy-on-edit
// (ADR 0075) repoints a slot by giving the scene a new version.
//
// TEMPO and RAMP (issue #339, ADR 0370): where a launch of the scene lands
// (by hand or the SONG CHAIN's; not a single cell's), the song's tempo jumps
// to TEMPO, or ramps to it, linear in beats, over RAMP bars of the meter
// there. Without a TEMPO the launch leaves the tempo alone.
//
// Normalisation (done when a Scene is built, and by normalize()):
//   - beats: 0 is AUTO; otherwise clamped to 1..max_beats;
//   - tempo_bpm: not a number, 0 or less is none (0); otherwise clamped to
//     min_tempo_bpm..max_tempo_bpm; ramp_bars at most max_ramp_bars;
//   - slots: normalize(contents, tracks) makes exactly one per track
//     (missing ones empty, extra ones dropped); a Scene keeps the count it
//     is given (the engine gives its track count).

#include <pun/engine/clip.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pun::engine {

using SceneId = std::uint32_t;

inline constexpr SceneId no_scene = 0; // ids start at 1, never reused

// Who launched a scene: a hand launch (Engine::launch_scene, stop_all), or
// the SONG CHAIN playing its steps (ADR 0170, #145). A hand launch is the
// one that HOLDs the chain (ADR 0074).
enum class SceneLaunchSource : std::uint8_t {
    hand,
    chain,
};

struct SceneContents {
    static constexpr std::uint32_t auto_beats = 0; // AUTO: the longest clip in the slots
    static constexpr std::uint32_t max_beats = 1024; // 256 bars of 4/4
    static constexpr double no_tempo = 0.0; // keep the tempo playing
    static constexpr double min_tempo_bpm = 20.0; // a set's range (set_state.hpp)
    static constexpr double max_tempo_bpm = 300.0;
    static constexpr std::uint32_t max_ramp_bars = 16;

    std::string name;
    std::vector<ClipId> slots; // one per track; no_clip: empty
    std::uint32_t beats = auto_beats; // the length in beats (ADR 0323); 0: AUTO
    LaunchQuantize quantize = LaunchQuantize::project;
    double tempo_bpm = no_tempo;     // TEMPO (issue #339)
    std::uint32_t ramp_bars = 0;     // RAMP: 0 jumps; kept without a TEMPO, where it does nothing

    [[nodiscard]] bool is_auto() const noexcept { return beats == auto_beats; }
    [[nodiscard]] bool has_tempo() const noexcept { return tempo_bpm > 0.0; }
    friend bool operator==(const SceneContents&, const SceneContents&) = default;
};

// A use of a clip by a scene: slot `track` of scene `scene` (ADR 0075's
// second list of uses, ClipUsage::scenes).
struct SceneSlot {
    SceneId scene = no_scene;
    std::uint32_t track = 0;
    friend constexpr bool operator==(const SceneSlot&, const SceneSlot&) = default;
};

// Scene launch (issue #59; Engine::scene_launch_state): the scene playing
// (the last launch that landed; no_scene: none) and the launch waiting for
// its quantize point (no_scene with stop_pending: STOP ALL waits).
struct SceneLaunchState {
    SceneId playing = no_scene;
    SceneId pending = no_scene;
    bool stop_pending = false;

    [[nodiscard]] bool waiting() const noexcept { return pending != no_scene || stop_pending; }
};

// The result of a scene edit, undo or redo (Engine::edit_scene ...).
enum class SceneEditStatus : std::uint8_t {
    done,      // a new version published
    unchanged, // the edit changes nothing: no version, no undo step
    no_such_scene, // no such scene
    no_such_clip, // a slot names a clip that doesn't exist, or no such track: refused
    nothing,   // undo / redo: no step to take
};

struct SceneEditResult {
    SceneEditStatus status = SceneEditStatus::no_such_scene;
    std::uint64_t version = 0; // the scene's version now (0: no scene)

    [[nodiscard]] explicit operator bool() const noexcept { return status == SceneEditStatus::done; }
};

// The rules in the header comment, without touching the slot count.
[[nodiscard]] SceneContents normalize(SceneContents contents);
// The same, with exactly `tracks` slots.
[[nodiscard]] SceneContents normalize(SceneContents contents, std::size_t tracks);

// One immutable version of a scene. Built on the control thread; the audio
// thread reads it through a SceneSet snapshot (scene_store.hpp).
class Scene {
public:
    Scene(SceneId id, std::uint64_t version, SceneContents contents);

    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    [[nodiscard]] SceneId id() const noexcept { return id_; }
    // 1 for a new scene, +1 for every change.
    [[nodiscard]] std::uint64_t version() const noexcept { return version_; }
    [[nodiscard]] const SceneContents& contents() const noexcept { return contents_; }
    [[nodiscard]] const std::string& name() const noexcept { return contents_.name; }
    [[nodiscard]] std::size_t slot_count() const noexcept { return contents_.slots.size(); }
    // The slot's clip (no_clip: empty, or no such track).
    [[nodiscard]] ClipId slot(std::size_t track) const noexcept
    {
        return track < contents_.slots.size() ? contents_.slots[track] : no_clip;
    }

private:
    SceneId id_;
    std::uint64_t version_;
    SceneContents contents_;
};

} // namespace pun::engine
