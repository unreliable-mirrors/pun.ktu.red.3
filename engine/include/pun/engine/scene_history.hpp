// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Undo / redo per scene (issue #58), the clip history's design (ADR 0072,
// clip_history.hpp): the last 50 gestures of each scene, for the session
// only. Control thread.
//
// A step holds the scene version from before the gesture and the one it
// made (shared pointers to immutable versions). Undo republishes `before`'s
// contents as a new version and moves the step to the redo list; redo
// republishes `after`'s. A new gesture clears the redo list; past the depth
// the oldest step is dropped. A drag (continues_gesture) folds into the last
// step while that step made the current version.
//
// Not steps: creating, duplicating, deleting and reordering scenes (a
// delete is undone by Engine::undo_delete_scene, which brings the scene's
// steps back with it), and the slot repoints copy-on-edit makes (the clip's
// copy step owns those, ADR 0075).

#include <pun/engine/scene.hpp>

#include <cstddef>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace pun::engine {

struct SceneHistoryStep {
    std::shared_ptr<const Scene> before; // the version before the gesture
    std::shared_ptr<const Scene> after;  // the version it made
};

class SceneHistory {
public:
    static constexpr std::size_t default_depth = 50;

    struct Steps {
        std::deque<SceneHistoryStep> undo; // oldest first
        std::vector<SceneHistoryStep> redo; // the next redo last
    };

    explicit SceneHistory(std::size_t depth = default_depth) : depth_(depth < 1 ? 1 : depth) {}

    // A new gesture (before and after: the same scene, both non-null;
    // otherwise ignored). Clears the scene's redo steps.
    void push(std::shared_ptr<const Scene> before, std::shared_ptr<const Scene> after);
    // The same gesture going on: if the scene's last step made `before` and
    // nothing was undone since, its `after` becomes `after`; else as push().
    void extend(std::shared_ptr<const Scene> before, std::shared_ptr<const Scene> after);

    std::optional<SceneHistoryStep> take_undo(SceneId scene);
    std::optional<SceneHistoryStep> take_redo(SceneId scene);
    // Puts back a step taken by take_undo / take_redo whose republish failed.
    void untake_undo(SceneId scene, SceneHistoryStep step);
    void untake_redo(SceneId scene, SceneHistoryStep step);

    [[nodiscard]] std::size_t undo_count(SceneId scene) const noexcept;
    [[nodiscard]] std::size_t redo_count(SceneId scene) const noexcept;

    // A deleted scene's steps, taken out to be put back if the delete is
    // undone.
    [[nodiscard]] Steps extract(SceneId scene);
    void put_back(SceneId scene, Steps steps);
    void forget(SceneId scene) { scenes_.erase(scene); }
    // Every scene's steps go (a set opened, issue #138).
    void clear() noexcept { scenes_.clear(); }
    [[nodiscard]] std::size_t depth() const noexcept { return depth_; }

private:
    std::map<SceneId, Steps> scenes_;
    std::size_t depth_;
};

} // namespace pun::engine
