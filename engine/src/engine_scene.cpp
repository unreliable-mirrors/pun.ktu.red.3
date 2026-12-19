// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Scenes (issue #58, ADR 0074): create, edit, duplicate, delete, reorder;
// scene slots as uses of clips (ADR 0075). Control thread only: the
// audio thread sees scenes as the SceneSet it acquires each block.

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <utility>

namespace pun::engine {

namespace {

SceneEditResult scene_result(SceneEditStatus status, const std::shared_ptr<const Scene>& scene)
{
    SceneEditResult r;
    r.status = status;
    r.version = scene != nullptr ? scene->version() : 0;
    return r;
}

} // namespace

std::vector<SceneSlot> Engine::clip_scene_slots(ClipId clip) const
{
    std::vector<SceneSlot> slots;
    if (clip == no_clip) {
        return slots;
    }
    std::vector<SceneId> ids = scene_store_.order();
    std::sort(ids.begin(), ids.end());
    for (const SceneId id : ids) {
        const std::shared_ptr<const Scene> s = scene_store_.get(id);
        for (std::size_t t = 0; t < s->slot_count(); ++t) {
            if (s->slot(t) == clip) {
                slots.push_back({id, static_cast<std::uint32_t>(t)});
            }
        }
    }
    return slots;
}

SceneContents Engine::scene_contents_for_store(SceneContents contents) const
{
    contents = normalize(std::move(contents), track_count_);
    for (ClipId& c : contents.slots) {
        if (c != no_clip && clip_store_.get(c) == nullptr) {
            c = no_clip;
        }
    }
    return contents;
}

bool Engine::repoint_slot(SceneId scene, std::size_t track, ClipId from, ClipId to)
{
    const std::shared_ptr<const Scene> s = scene_store_.get(scene);
    if (s == nullptr || s->slot(track) != from || track >= s->slot_count()) {
        return false;
    }
    SceneContents contents = s->contents();
    contents.slots[track] = to;
    return scene_store_.update(scene, std::move(contents));
}

SceneId Engine::create_scene(SceneContents contents, std::size_t at)
{
    const SceneId id = scene_store_.create(scene_contents_for_store(std::move(contents)), at);
    plan_scene_tempos(); // issue #339
    return id;
}

SceneId Engine::duplicate_scene(SceneId scene)
{
    const SceneId copy = scene_store_.duplicate(scene);
    // SCENE modulators (issue #258, ADR 0303): the copy takes the original's values.
    bool any = false;
    for (std::size_t m = 0; copy != no_scene && m < modulator_count; ++m) {
        if (const std::optional<float> v = modulator_scene_value(m, scene)) {
            std::vector<ModSceneValue>& list = mod_scene_values_[m];
            const auto it = std::lower_bound(list.begin(), list.end(), copy,
                                             [](const ModSceneValue& x, SceneId id) { return x.scene < id; });
            list.insert(it, ModSceneValue{copy, *v});
            any = true;
        }
    }
    if (any) {
        publish_mod_scene_values();
        bump_set_revision(set_change_modulators);
    }
    return copy;
}

bool Engine::delete_scene(SceneId scene)
{
    if (scene_store_.get(scene) == nullptr || !scene_store_.remove(scene)) {
        return false;
    }
    // Its chain steps go with it (ADR 0170).
    ChainContents chain = chain_store_.contents();
    if (std::erase_if(chain.steps, [scene](const ChainStep& step) { return step.scene == scene; }) > 0) {
        (void)chain_store_.set(std::move(chain));
    }
    // Its SCENE modulator values go too (issue #258, ADR 0303).
    bool mod_values = false;
    for (std::size_t m = 0; m < modulator_count; ++m) {
        const auto of_scene = [scene](const ModSceneValue& v) { return v.scene == scene; };
        mod_values = std::erase_if(mod_scene_values_[m], of_scene) > 0 || mod_values;
    }
    if (mod_values) {
        publish_mod_scene_values();
    }
    plan_scene_tempos(); // issue #339
    return true;
}

ScenesPart Engine::capture_scenes() const
{
    ScenesPart p;
    p.scenes.reserve(scene_store_.size());
    for (const SceneId id : scene_store_.order()) {
        if (std::shared_ptr<const Scene> s = scene_store_.get(id)) {
            p.scenes.push_back(std::move(s));
        }
    }
    return p;
}

bool Engine::restore_scenes(const ScenesPart& want)
{
    bool changed = false;
    // Taken out: the scenes `want` hasn't (a creation undone, a delete redone).
    bool removed = false;
    for (const SceneId id : std::vector<SceneId>(scene_store_.order())) {
        if (want.find(id) == nullptr && scene_store_.remove(id)) {
            removed = true;
        }
    }
    // Brought back under their ids, or their contents put back.
    for (std::size_t i = 0; i < want.scenes.size(); ++i) {
        const std::shared_ptr<const Scene>& w = want.scenes[i];
        if (w == nullptr) {
            continue;
        }
        const SceneContents contents = scene_contents_for_store(w->contents());
        const std::shared_ptr<const Scene> now = scene_store_.get(w->id());
        if (now == nullptr) {
            std::shared_ptr<const Scene> back = w;
            if (!(contents == w->contents())) {
                // A slot's clip went meanwhile: back with that slot empty.
                back = std::make_shared<const Scene>(w->id(), w->version() + 1, contents);
            }
            changed = scene_store_.restore(std::move(back), i) || changed;
        } else if (!(now->contents() == contents)) {
            changed = scene_store_.update(w->id(), contents) || changed;
        }
    }
    // The order.
    for (std::size_t i = 0; i < want.scenes.size(); ++i) {
        const SceneId id = want.scenes[i] != nullptr ? want.scenes[i]->id() : no_scene;
        if (id != no_scene && scene_store_.index_of(id) != i && scene_store_.index_of(id) != no_index) {
            changed = scene_store_.move(id, i) || changed;
        }
    }
    if (removed) {
        // Their SONG CHAIN steps go with them, as with a delete.
        (void)chain_store_.set(chain_contents_for_store(chain_store_.contents()));
    }
    changed = changed || removed;
    if (changed) {
        plan_scene_tempos(); // issue #339
    }
    return changed;
}

bool Engine::move_scene(SceneId scene, std::size_t to)
{
    return scene_store_.move(scene, to);
}

SceneEditResult Engine::edit_scene(SceneId scene, SceneContents contents, bool /*continues_gesture*/)
{
    const std::shared_ptr<const Scene> before = scene_store_.get(scene);
    if (before == nullptr) {
        return {};
    }
    contents = normalize(std::move(contents), track_count_);
    for (const ClipId c : contents.slots) {
        if (c != no_clip && clip_store_.get(c) == nullptr) {
            return scene_result(SceneEditStatus::no_such_clip, before);
        }
    }
    if (contents.name.empty()) {
        contents.name = before->name(); // a scene always has a name
    }
    if (contents == before->contents()) {
        return scene_result(SceneEditStatus::unchanged, before);
    }
    if (!scene_store_.update(scene, std::move(contents))) {
        return {};
    }
    plan_scene_tempos(); // issue #339
    return scene_result(SceneEditStatus::done, scene_store_.get(scene));
}

SceneEditResult Engine::set_scene_slot(SceneId scene, std::size_t track, ClipId clip, bool /*continues_gesture*/)
{
    const std::shared_ptr<const Scene> s = scene_store_.get(scene);
    if (s == nullptr) {
        return {};
    }
    if (track >= s->slot_count()) {
        return scene_result(SceneEditStatus::no_such_clip, s);
    }
    SceneContents contents = s->contents();
    contents.slots[track] = clip;
    return edit_scene(scene, std::move(contents));
}

std::uint32_t Engine::scene_length_beats(SceneId scene) const
{
    const std::shared_ptr<const Scene> s = scene_store_.get(scene);
    if (s == nullptr) {
        return 0;
    }
    if (!s->contents().is_auto()) {
        return s->contents().beats;
    }
    std::uint32_t beats = 0;
    for (const ClipId id : s->contents().slots) {
        if (const std::shared_ptr<const Clip> c = id != no_clip ? clip_store_.get(id) : nullptr; c != nullptr) {
            beats = std::max(beats, c->beats());
        }
    }
    return beats; // 0: AUTO with no clips
}

std::uint32_t Engine::scene_length_bars(SceneId scene) const
{
    if (scene_store_.get(scene) == nullptr) {
        return 0;
    }
    return bars_holding(scene_length_beats(scene), beats_per_bar());
}

ClipEditResult Engine::edit_scene_clip(SceneId scene, std::size_t track, const ClipEdit& edit,
                                       bool /*continues_gesture*/)
{
    const std::shared_ptr<const Scene> s = scene_store_.get(scene);
    const std::shared_ptr<const Clip> clip = s != nullptr ? clip_store_.get(s->slot(track)) : nullptr;
    if (clip == nullptr) {
        return {};
    }
    return edit_scene_clip_contents(scene, track, apply_edit(clip->contents(), edit));
}

ClipEditResult Engine::edit_scene_clip_contents(SceneId scene, std::size_t track, ClipContents contents,
                                                bool /*continues_gesture*/)
{
    (void)drop_unused_copies();
    const std::shared_ptr<const Scene> s = scene_store_.get(scene);
    const ClipId id = s != nullptr ? s->slot(track) : no_clip;
    const std::shared_ptr<const Clip> before = id != no_clip ? clip_store_.get(id) : nullptr;
    if (before == nullptr) {
        return {};
    }
    const SceneSlot slot{scene, static_cast<std::uint32_t>(track)};
    ClipUsage usage = clip_usage(id);
    // The track playing this clip from this scene's launch (or waiting to,
    // issue #59) goes with the slot: not another use, and moved to the copy.
    const bool follows = plays_from_scene(track, scene, id);
    bool other = false;
    for (const std::uint32_t t : usage.tracks) {
        other = other || !(follows && t == track);
    }
    for (const SceneSlot& u : usage.scenes) {
        other = other || !(u == slot);
    }
    if (clip_store_.linked(id) || !other) {
        return edit_clip_contents(id, std::move(contents), false); // in place
    }
    if (clip_recording(id)) {
        ClipEditResult r;
        r.status = ClipEditStatus::recording;
        r.version = before->version();
        r.clip = id;
        return r;
    }
    contents = normalize(std::move(contents));
    if (contents == before->contents()) {
        ClipEditResult r;
        r.status = ClipEditStatus::unchanged;
        r.version = before->version();
        r.clip = id;
        return r;
    }
    // Copy on edit for this slot: the copy is published, then the slot
    // repointed, and the track playing it from this scene with it (a
    // seamless repoint, ADR 0075); every other use keeps the original.
    const ClipId copy = clip_store_.duplicate(id, std::move(contents));
    if (copy == no_clip) {
        return {};
    }
    if (follows && !repoint(track, id, copy)) {
        (void)clip_store_.remove(copy);
        ClipEditResult r;
        r.status = ClipEditStatus::busy;
        r.version = before->version();
        r.clip = id;
        return r;
    }
    (void)repoint_slot(scene, track, id, copy);
    const std::shared_ptr<const Clip> made = clip_store_.get(copy);
    ClipEditResult r;
    r.status = ClipEditStatus::done;
    r.version = made->version();
    r.clip = copy;
    r.original = id;
    r.copied = true;
    if (follows) {
        usage.tracks.erase(std::remove(usage.tracks.begin(), usage.tracks.end(), static_cast<std::uint32_t>(track)),
                           usage.tracks.end());
    }
    r.kept_by = std::move(usage.tracks);
    usage.scenes.erase(std::remove(usage.scenes.begin(), usage.scenes.end(), slot), usage.scenes.end());
    r.kept_in = std::move(usage.scenes);
    return r;
}

bool Engine::plays_from_scene(std::size_t track, SceneId scene, ClipId clip) const
{
    if (scene == no_scene || clip == no_clip || track >= players_.size()) {
        return false;
    }
    const TrackClip tc = current_track_clip(track);
    return (tc.playing == clip && tc.scene == scene) || (tc.pending == clip && tc.pending_scene == scene);
}

} // namespace pun::engine
