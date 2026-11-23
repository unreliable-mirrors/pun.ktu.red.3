// Clip editing with undo / redo (issue #37, ADR 0056, 0072). Control thread
// only: the audio thread sees the results as new clip versions in the
// ClipSet it acquires each block.

#include <pun/engine/engine.hpp>

#include <utility>

namespace pun::engine {

namespace {

ClipEditResult result(ClipEditStatus status, const std::shared_ptr<const Clip>& clip)
{
    return {status, clip != nullptr ? clip->version() : 0};
}

} // namespace

bool Engine::clip_recording(ClipId clip) const
{
    if (clip == no_clip) {
        return false;
    }
    for (const RecControl& c : rec_controls_) {
        if (c.pass.active && c.pass.clip == clip) {
            return true; // taken up: recording (or ended, not yet collected)
        }
        if (c.next_clip == clip) {
            return true; // armed (pressed), not yet taken up by update_recording()
        }
    }
    return false;
}

ClipEditResult Engine::edit_clip(ClipId clip, const ClipEdit& edit, bool continues_gesture)
{
    const std::shared_ptr<const Clip> before = clip_store_.get(clip);
    if (before == nullptr) {
        return {};
    }
    return edit_clip_contents(clip, apply_edit(before->contents(), edit), continues_gesture);
}

ClipEditResult Engine::edit_clip_contents(ClipId clip, ClipContents contents, bool continues_gesture)
{
    std::shared_ptr<const Clip> before = clip_store_.get(clip);
    if (before == nullptr) {
        return {};
    }
    if (clip_recording(clip)) {
        return result(ClipEditStatus::recording, before);
    }
    contents = normalize(std::move(contents));
    if (contents == before->contents()) {
        return result(ClipEditStatus::unchanged, before);
    }
    if (!clip_store_.update(clip, std::move(contents))) {
        return {};
    }
    std::shared_ptr<const Clip> after = clip_store_.get(clip);
    const ClipEditResult r = result(ClipEditStatus::done, after);
    if (continues_gesture) {
        clip_history_.extend(std::move(before), std::move(after));
    } else {
        clip_history_.push(std::move(before), std::move(after));
    }
    return r;
}

ClipEditResult Engine::undo_clip(ClipId clip)
{
    const std::shared_ptr<const Clip> now = clip_store_.get(clip);
    if (now == nullptr) {
        clip_history_.forget(clip);
        return {};
    }
    if (clip_recording(clip)) {
        return result(ClipEditStatus::recording, now);
    }
    std::optional<ClipHistoryStep> step = clip_history_.take_undo(clip);
    if (!step) {
        return result(ClipEditStatus::nothing, now);
    }
    if (!clip_store_.update(clip, step->before->contents())) {
        clip_history_.untake_undo(clip, std::move(*step));
        return {};
    }
    return result(ClipEditStatus::done, clip_store_.get(clip));
}

ClipEditResult Engine::redo_clip(ClipId clip)
{
    const std::shared_ptr<const Clip> now = clip_store_.get(clip);
    if (now == nullptr) {
        clip_history_.forget(clip);
        return {};
    }
    if (clip_recording(clip)) {
        return result(ClipEditStatus::recording, now);
    }
    std::optional<ClipHistoryStep> step = clip_history_.take_redo(clip);
    if (!step) {
        return result(ClipEditStatus::nothing, now);
    }
    if (!clip_store_.update(clip, step->after->contents())) {
        clip_history_.untake_redo(clip, std::move(*step));
        return {};
    }
    return result(ClipEditStatus::done, clip_store_.get(clip));
}

} // namespace pun::engine
