// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Undo / redo per clip (issue #37, ADR 0056, 0072): the last 50 gestures of
// each clip, for the session only. Control thread; no part of it runs on
// the audio thread.
//
// A step holds the clip version from before the gesture and the one it
// made: shared pointers to immutable versions, so a step costs two
// pointers, never a copy of the notes. (Holding them keeps those versions
// alive, on the control side.) Undo republishes `before`'s contents as a new
// version and moves the step to the redo list; redo republishes `after`'s
// and moves it back. A new gesture clears the redo list. Past the depth the
// oldest step is dropped.
//
// A gesture is one step whatever it publishes on the way: a drag
// (Engine::edit_clip with continues_gesture), a whole ● REC pass, one
// + ADD LAST.

#include <pun/engine/clip.hpp>
#include <pun/engine/scene.hpp>

#include <cstddef>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace pun::engine {

struct ClipHistoryStep {
    std::shared_ptr<const Clip> before; // the version before the gesture
    std::shared_ptr<const Clip> after;  // the version it made
    // A copy step (issue #39): the gesture copied a shared clip for one use.
    // `before` is then the original's version (another clip id), `after`
    // the copy's, and `track` the use that was repointed to the copy.
    // Undoing it repoints that use back to the original (Engine::undo_clip).
    ClipId copied_from = no_clip;
    std::size_t track = 0;
    // Scenes (issue #58): an edit started from a scene cell copied for that
    // slot (scene `scene`, slot `track`); undoing it points the slot back.
    SceneId scene = no_scene;
    // PRINT FX (issue #446): a copy step that printed the MIDI FX in
    // `printed` (a bit per slot) of `track` into the copy; undoing it also
    // switches them back ON. `print` marks the step (printed may be 0).
    bool print = false;
    std::uint32_t printed = 0;
};

class ClipHistory {
public:
    static constexpr std::size_t default_depth = 50;

    explicit ClipHistory(std::size_t depth = default_depth) : depth_(depth < 1 ? 1 : depth) {}

    // A new gesture on before's clip (before and after: the same clip, both
    // non-null; otherwise ignored). Clears the clip's redo steps; drops the
    // oldest step past the depth.
    void push(std::shared_ptr<const Clip> before, std::shared_ptr<const Clip> after);

    // A gesture that copied `original` into `copy` for `track` (issue #39):
    // a copy step on the copy's id (both non-null, different ids; otherwise
    // ignored). The copy's later edits stack on it; a drag continuing it
    // (extend) folds into it and keeps it a copy step.
    void push_copy(std::shared_ptr<const Clip> original, std::shared_ptr<const Clip> copy, std::size_t track,
                   SceneId scene = no_scene);
    // PRINT FX (issue #446): a copy step that printed the MIDI FX in `slots`
    // (ClipHistoryStep::print).
    void push_print(std::shared_ptr<const Clip> original, std::shared_ptr<const Clip> print, std::size_t track,
                    SceneId scene, std::uint32_t slots);
    // Drops the clip's last redo step (an undone copy step has no redo).
    void discard_redo(ClipId clip);

    // The same gesture going on (a drag): if the clip's last undo step made
    // `before` (the same version object) and nothing was undone since, its
    // `after` becomes `after`; otherwise a new step, as push().
    void extend(std::shared_ptr<const Clip> before, std::shared_ptr<const Clip> after);

    // Undo: the clip's last step, moved to its redo list (none: empty).
    std::optional<ClipHistoryStep> take_undo(ClipId clip);
    // Redo: the clip's last undone step, moved back to its undo list.
    std::optional<ClipHistoryStep> take_redo(ClipId clip);
    // Puts back a step taken by take_undo / take_redo whose republish failed.
    void untake_undo(ClipId clip, ClipHistoryStep step);
    void untake_redo(ClipId clip, ClipHistoryStep step);

    [[nodiscard]] std::size_t undo_count(ClipId clip) const noexcept;
    [[nodiscard]] std::size_t redo_count(ClipId clip) const noexcept;
    // The step undo would take back (nullptr if none).
    [[nodiscard]] const ClipHistoryStep* next_undo(ClipId clip) const noexcept;
    [[nodiscard]] const ClipHistoryStep* next_redo(ClipId clip) const noexcept;

    // The clip is gone: its steps go too.
    void forget(ClipId clip) { clips_.erase(clip); }
    // Every clip's steps go (a set opened, issue #138).
    void clear() noexcept { clips_.clear(); }
    [[nodiscard]] std::size_t depth() const noexcept { return depth_; }

private:
    struct Steps {
        std::deque<ClipHistoryStep> undo; // oldest first
        std::vector<ClipHistoryStep> redo; // the next redo last
    };
    std::map<ClipId, Steps> clips_;
    std::size_t depth_;
};

} // namespace pun::engine
