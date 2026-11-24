#pragma once

// The scene model (issue #58, ADR 0004, 0074): a row of the session grid.
// A scene has a name, one slot per track (a clip id, or empty), a length
// (whole bars, or AUTO: the longest clip in its slots), a follow action
// (THEN: LOOP, NEXT, GO TO a scene, STOP) with a repeat count, and a launch
// quantize. Launching a scene (#59) and running its follow action (#60)
// build on this.
//
// Like a clip (clip.hpp), a Scene is immutable: an edit builds new
// SceneContents (a plain value) and the SceneStore turns it into a new
// Scene version and publishes it (scene_store.hpp). Slots hold clip ids,
// never clips: a slot follows its clip's versions, and copy-on-edit
// (ADR 0075) repoints a slot by giving the scene a new version.
//
// Normalisation (done when a Scene is built, and by normalize()):
//   - bars: 0 is AUTO; otherwise clamped to 1..max_bars;
//   - repeat clamped to 1..max_repeat;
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

// THEN, the follow action at the end of the scene's length x repeat (#60).
enum class SceneThen : std::uint8_t {
    loop,  // play the scene again (the default)
    next,  // the next scene in the order
    go_to, // the scene `go_to`
    stop,  // stop every track
};

// Who launched a scene (issue #60): a hand launch (Engine::launch_scene,
// stop_all) or the playing scene's follow action (its THEN at the end of
// its length x repeat). Phase 6 (the SONG CHAIN) adds its own source: a
// hand launch is the one that HOLDs the chain (ADR 0074).
enum class SceneLaunchSource : std::uint8_t {
    hand,
    follow,
};

struct SceneContents {
    static constexpr std::uint32_t auto_bars = 0; // AUTO: the longest clip in the slots
    static constexpr std::uint32_t max_bars = 256;
    static constexpr std::uint32_t max_repeat = 99;

    std::string name;
    std::vector<ClipId> slots; // one per track; no_clip: empty
    std::uint32_t bars = auto_bars;
    SceneThen then = SceneThen::loop;
    // THEN GO TO's scene. Kept while THEN is something else, so switching
    // back to GO TO finds it again. A removed scene here is the follow
    // action's case (#60).
    SceneId go_to = no_scene;
    std::uint32_t repeat = 1; // ×N: the length is played N times before THEN
    LaunchQuantize quantize = LaunchQuantize::project;

    [[nodiscard]] bool is_auto() const noexcept { return bars == auto_bars; }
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
    no_scene,  // no such scene
    no_clip,   // a slot names a clip that doesn't exist, or no such track: refused
    nothing,   // undo / redo: no step to take
};

struct SceneEditResult {
    SceneEditStatus status = SceneEditStatus::no_scene;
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
