// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The view model's SCENES part (issue #88; ADR 0074, 0098-0100): the polled
// scenes, track clips and the grid's clips, and the scene commands.

#include <pun/ui/view_model.hpp>

#include <pun/ui/song_chain.hpp>

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <span>

namespace pun::ui {

namespace {

constexpr double scene_clips_poll_ms = 250.0; // a CLIP BAR edit, a use: four times a second

bool same_track_clip(const engine::TrackClip& a, const engine::TrackClip& b) noexcept
{
    return a.playing == b.playing && a.pending == b.pending && a.scene == b.scene && a.pending_scene == b.pending_scene;
}

// Issue #460: the labels of the set's UNDO steps, "<WHAT> <SCENE>".
std::string scene_label(const engine::Engine& eng, std::string_view what, engine::SceneId scene)
{
    const auto s = eng.scene_store().get(scene);
    std::string label(what);
    label += ' ';
    label += s != nullptr ? s->name() : std::string("SCENE");
    return label;
}

// "T03" for track 2.
std::string slot_track_word(std::size_t track)
{
    const std::size_t n = track + 1;
    return (n < 10 ? "T0" : "T") + std::to_string(n);
}

// What an edit of a scene's contents changed: its label word and merge key
// (a - / + run of LENGTH, TEMPO or RAMP on a scene folds; the rest never).
struct SceneEditTag {
    std::string what;
    std::uint64_t merge = 0;
};

SceneEditTag scene_edit_tag(const engine::SceneContents& a, const engine::SceneContents& b, engine::SceneId scene)
{
    const auto n = static_cast<std::uint64_t>(scene);
    if (a.name != b.name && !b.name.empty()) {
        return {"RENAME", 0};
    }
    if (a.slots != b.slots) {
        for (std::size_t t = 0; t < std::max(a.slots.size(), b.slots.size()); ++t) {
            const auto x = t < a.slots.size() ? a.slots[t] : engine::no_clip;
            const auto y = t < b.slots.size() ? b.slots[t] : engine::no_clip;
            if (x != y) {
                return {(y == engine::no_clip ? "REMOVE " : "PUT ") + slot_track_word(t), 0};
            }
        }
    }
    if (a.beats != b.beats) {
        return {a.is_auto() || b.is_auto() ? "LENGTH AUTO" : "LENGTH", a.is_auto() || b.is_auto() ? 0 : merge_key("scene.length", n)};
    }
    if (a.tempo_bpm != b.tempo_bpm) {
        return {"TEMPO", a.has_tempo() && b.has_tempo() ? merge_key("scene.tempo", n) : 0};
    }
    if (a.ramp_bars != b.ramp_bars) {
        return {"RAMP", merge_key("scene.ramp", n)};
    }
    if (a.quantize != b.quantize) {
        return {"LAUNCH Q", 0};
    }
    return {"EDIT", 0};
}

} // namespace

const ViewModel::SceneClip* ViewModel::ScenesView::clip(engine::ClipId id) const noexcept
{
    const auto it = std::lower_bound(clips.begin(), clips.end(), id,
                                     [](const SceneClip& c, engine::ClipId v) { return c.id < v; });
    return it != clips.end() && it->id == id ? &*it : nullptr;
}

const ViewModel::SceneRow* ViewModel::ScenesView::find(engine::SceneId id) const noexcept
{
    const auto i = index_of(id);
    return i < scenes.size() ? &scenes[i] : nullptr;
}

std::size_t ViewModel::ScenesView::index_of(engine::SceneId id) const noexcept
{
    for (std::size_t i = 0; i < scenes.size(); ++i) {
        if (scenes[i].id == id) {
            return i;
        }
    }
    return scenes.size();
}

void ViewModel::refresh_scenes()
{
    const auto& store = engine_.scene_store();
    std::vector<SceneRow> rows;
    rows.reserve(store.size());
    for (const auto id : store.order()) {
        const auto scene = store.get(id);
        if (!scene) {
            continue;
        }
        SceneRow r;
        r.id = id;
        r.version = scene->version();
        r.contents = scene->contents();
        r.length_bars = std::max<std::uint32_t>(1, engine_.scene_length_bars(id));
        rows.push_back(std::move(r));
    }
    scenes_.scenes = std::move(rows);
    scenes_.generation = store.generation();
}

ViewModel::SceneClip ViewModel::scene_clip_of(engine::ClipId id, const engine::Clip& clip, std::size_t uses) const
{
    SceneClip c;
    c.id = id;
    c.version = clip.version();
    c.name = clip.name();
    // In bars of the set's meter (ADR 0323); the thumbnail is its first bar.
    const std::uint32_t meter = engine_.set_meter();
    c.beats = clip.beats();
    c.beats_per_bar = meter;
    c.bars = engine::bars_holding(c.beats, meter);
    c.uses = uses;
    c.linked = engine_.clip_linked(id);
    c.quantize = clip.quantize();
    constexpr engine::ClipTick sixteenth = engine::ticks_per_beat / 4;
    c.first_bar_steps = std::min<std::uint32_t>(meter * 4, static_cast<std::uint32_t>(c.first_bar.size()));
    for (const auto& note : clip.notes()) {
        if (const engine::ClipTick step = note.start / sixteenth; step < c.first_bar_steps) {
            c.first_bar[static_cast<std::size_t>(step)] = true;
        }
    }
    return c;
}

std::vector<ViewModel::SceneClip> ViewModel::set_clips() const
{
    std::vector<SceneClip> clips;
    const auto ids = engine_.clip_store().ids(); // ascending
    clips.reserve(ids.size());
    for (const auto id : ids) {
        const auto clip = engine_.clip_store().get(id);
        if (!clip) {
            continue;
        }
        const auto* shown = scenes_.clip(id); // the grid's: its uses counted
        clips.push_back(scene_clip_of(id, *clip, shown != nullptr ? shown->uses : 0));
    }
    return clips;
}

bool ViewModel::start_hear(std::size_t track, engine::ClipId clip)
{
    return engine_.start_hear(track, clip);
}

bool ViewModel::stop_hear()
{
    return engine_.stop_hear();
}

engine::HearStatus ViewModel::hear_status() const noexcept
{
    return engine_.hear_status();
}

void ViewModel::refresh_scene_clips()
{
    // Every clip in a slot or on a track, with its uses counted as
    // ClipUsage counts them (0075, 0098): the slots pointing at it and the
    // tracks whose current clip (playing or pending) it is.
    std::vector<std::pair<engine::ClipId, std::size_t>> uses;
    const auto count = [&](engine::ClipId id) {
        if (id == engine::no_clip) {
            return;
        }
        const auto it = std::find_if(uses.begin(), uses.end(), [id](const auto& u) { return u.first == id; });
        if (it == uses.end()) {
            uses.emplace_back(id, 1);
        } else {
            ++it->second;
        }
    };
    for (const auto& s : scenes_.scenes) {
        for (const auto id : s.contents.slots) {
            count(id);
        }
    }
    for (std::size_t t = 0; t < state_.track_count; ++t) {
        count(scenes_.tracks[t].current());
    }
    std::sort(uses.begin(), uses.end());
    std::vector<SceneClip> clips;
    clips.reserve(uses.size());
    for (const auto& [id, n] : uses) {
        const auto clip = engine_.clip_store().get(id);
        if (!clip) {
            continue;
        }
        clips.push_back(scene_clip_of(id, *clip, n));
    }
    scenes_.clips = std::move(clips);
    // AUTO lengths follow their clips.
    for (auto& s : scenes_.scenes) {
        s.length_bars = std::max<std::uint32_t>(1, engine_.scene_length_bars(s.id));
    }
}

std::uint32_t ViewModel::poll_scenes(double now_ms)
{
    bool dirty = false;
    bool clips_now = false;
    // The scenes: copied only when the store published (one integer read).
    if (!scenes_polled_ || engine_.scene_store().generation() != scenes_.generation) {
        auto before = std::move(scenes_.scenes);
        refresh_scenes();
        dirty = !scenes_polled_ || before != scenes_.scenes;
        clips_now = true;
        scenes_polled_ = true;
    }
    // The launch state (an atomic) and every track's clip (seqlocks); the
    // demo's overlay goes over them.
    const auto launch = scenes_.launch;
    const auto tracks = scenes_.tracks;
    scenes_.launch = engine_.scene_launch_state();
    for (std::size_t t = 0; t < max_tracks; ++t) {
        scenes_.tracks[t] = t < state_.track_count ? engine_.track_clip(t) : engine::TrackClip{};
    }
    if (scenes_overlay_) {
        scenes_overlay_(scenes_);
    }
    if (launch.playing != scenes_.launch.playing || launch.pending != scenes_.launch.pending ||
        launch.stop_pending != scenes_.launch.stop_pending) {
        dirty = true;
    }
    for (std::size_t t = 0; t < max_tracks; ++t) {
        if (!same_track_clip(tracks[t], scenes_.tracks[t])) {
            dirty = true;
            clips_now = true; // a use moved
        }
    }
    // The clips: on a change, and four times a second (a CLIP BAR edit).
    if (clips_now || scene_clips_poll_ms_ < 0.0 || now_ms - scene_clips_poll_ms_ >= scene_clips_poll_ms) {
        scene_clips_poll_ms_ = now_ms;
        auto before = std::move(scenes_.clips);
        std::vector<std::uint32_t> lengths;
        lengths.reserve(scenes_.scenes.size());
        for (const auto& s : scenes_.scenes) {
            lengths.push_back(s.length_bars);
        }
        refresh_scene_clips();
        dirty = dirty || before != scenes_.clips;
        for (std::size_t i = 0; i < lengths.size() && i < scenes_.scenes.size(); ++i) {
            dirty = dirty || lengths[i] != scenes_.scenes[i].length_bars; // AUTO follows its clips
        }
    }
    return dirty ? dirty_scenes : dirty_none;
}

// ---------------------------------------------------------------------------
// Commands

bool ViewModel::launch_scene(engine::SceneId scene)
{
    pending_dirty_ |= dirty_scenes;
    return engine_.launch_scene(scene);
}

bool ViewModel::launch_cell(engine::SceneId scene, std::size_t track)
{
    if (track >= engine_.track_count()) {
        return false;
    }
    pending_dirty_ |= dirty_scenes | dirty_clip_bar;
    return engine_.launch_cell(scene, track);
}

bool ViewModel::stop_all()
{
    pending_dirty_ |= dirty_scenes;
    return engine_.stop_all();
}

bool ViewModel::stop_track(std::size_t track)
{
    if (track >= engine_.track_count()) {
        return false;
    }
    pending_dirty_ |= dirty_scenes;
    return engine_.launch_stop(track);
}

void ViewModel::reread_scenes()
{
    refresh_scenes();
    refresh_scene_clips();
    refresh_chain();
    pending_dirty_ |= dirty_scenes | dirty_chain;
}

engine::SceneId ViewModel::create_scene(engine::SceneContents contents, std::size_t at)
{
    // Issue #460: a step; its undo takes the scene out, its redo brings it
    // back under its id.
    SetHistory::Transaction step(history_, "NEW SCENE", UndoScope::of_scenes());
    const auto id = engine_.create_scene(std::move(contents), at);
    step.relabel(scene_label(engine_, "NEW", id));
    refresh_scenes();
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes;
    return id;
}

engine::SceneId ViewModel::capture_scene()
{
    // What every track plays now (a pending launch counts: it is the track's
    // current clip, 0098's use).
    SetHistory::Transaction step(history_, "CAPTURE SCENE", UndoScope::of_scenes()); // issue #460
    engine::SceneContents contents;
    contents.slots.assign(engine_.track_count(), engine::no_clip);
    for (std::size_t t = 0; t < contents.slots.size(); ++t) {
        contents.slots[t] = engine_.track_clip(t).current();
    }
    const auto id = create_scene(std::move(contents));
    step.relabel(scene_label(engine_, "CAPTURE", id));
    return id;
}

engine::SceneId ViewModel::duplicate_scene(engine::SceneId scene)
{
    // Issue #460: one step with the SCENE modulators' values the copy takes.
    SetHistory::Transaction step(history_, scene_label(engine_, "DUPLICATE", scene),
                                 UndoScope{.modulators = true, .scenes = true});
    const auto id = engine_.duplicate_scene(scene);
    refresh_scenes();
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes;
    return id;
}

bool ViewModel::delete_scene(engine::SceneId scene)
{
    // Issue #460: one step with its SONG CHAIN steps and its SCENE modulator
    // values; undone, it comes back under its id at its place, with them.
    SetHistory::Transaction step(history_, scene_label(engine_, "DELETE", scene),
                                 UndoScope{.modulators = true, .scenes = true, .chain = true});
    const bool ok = engine_.delete_scene(scene);
    refresh_scenes();
    refresh_scene_clips();
    refresh_chain();
    pending_dirty_ |= dirty_scenes | dirty_chain;
    return ok;
}

bool ViewModel::move_scene(engine::SceneId scene, int direction)
{
    const auto at = engine_.scene_store().index_of(scene);
    if (at == engine::no_index || direction == 0) {
        return false;
    }
    const auto n = engine_.scene_store().size();
    if ((direction < 0 && at == 0) || (direction > 0 && at + 1 >= n)) {
        return false; // at an end
    }
    // Issue #460: a run of moves of a scene folds into one step.
    SetHistory::Transaction step(history_, scene_label(engine_, "MOVE", scene), UndoScope::of_scenes(),
                                 merge_key("scene.move", scene));
    const auto to = direction < 0 ? at - 1 : at + 1;
    const bool ok = engine_.move_scene(scene, to);
    refresh_scenes();
    pending_dirty_ |= dirty_scenes;
    return ok;
}

engine::SceneEditResult ViewModel::edit_scene(engine::SceneId scene, engine::SceneContents contents,
                                              bool continues_gesture)
{
    // Issue #460: a step named by what changed; the label read after, so a
    // rename names the new name.
    const auto before = engine_.scene_store().get(scene);
    const SceneEditTag tag = before != nullptr ? scene_edit_tag(before->contents(), contents, scene) : SceneEditTag{};
    SetHistory::Transaction step(history_, scene_label(engine_, tag.what, scene), UndoScope::of_scenes(), tag.merge);
    const auto r = engine_.edit_scene(scene, std::move(contents), continues_gesture);
    step.relabel(scene_label(engine_, tag.what, scene));
    refresh_scenes();
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes;
    return r;
}

engine::SceneEditResult ViewModel::set_scene_slot(engine::SceneId scene, std::size_t track, engine::ClipId clip)
{
    // Issue #460: a step ("PUT T03 SCENE_002", "REMOVE T03 SCENE_002"); inside
    // FROM SET's copy (#461) part of its step.
    const auto what = (clip == engine::no_clip ? "REMOVE " : "PUT ") + slot_track_word(track);
    SetHistory::Transaction put(history_, scene_label(engine_, what, scene), UndoScope::of_scenes());
    const auto r = engine_.set_scene_slot(scene, track, clip);
    refresh_scenes();
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes;
    return r;
}

bool ViewModel::set_clip_linked_of(engine::ClipId clip, bool linked)
{
    // Issue #459: a step of the set's UNDO, as the CLIP BAR's SHARE.
    SetHistory::Transaction step(history_, clip_step_label(linked ? "SHARE LINKED" : "SHARE COPY", clip),
                                 UndoScope::of_clips());
    const bool ok = engine_.set_clip_linked(clip, linked);
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes | dirty_clip_bar;
    return ok;
}

engine::ClipEditResult ViewModel::set_cell_quantize(engine::SceneId scene, std::size_t track,
                                                    engine::LaunchQuantize quantize)
{
    const auto s = engine_.scene_store().get(scene);
    const auto id = s ? s->slot(track) : engine::no_clip;
    const auto clip = engine_.clip_store().get(id);
    if (!clip) {
        return {};
    }
    auto contents = clip->contents();
    contents.quantize = quantize;
    // Issue #459: a clip edit, a step of the set's UNDO (a copy for the slot
    // points the slot back when undone); issue #460: with the scene slot.
    SetHistory::Transaction step(history_, clip_step_label("LAUNCH Q", id), UndoScope{.clips = true, .scenes = true});
    const auto r = engine_.edit_scene_clip_contents(scene, track, std::move(contents));
    refresh_scenes();
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes | dirty_clip_bar;
    return r;
}

engine::ClipId ViewModel::create_clip(engine::ClipContents contents)
{
    // Issue #460: a step of the set's UNDO (SCENES' clip list joins it to
    // the slot it fills; undone, the clip goes once nothing uses it); inside
    // FROM SET's copy (#461) part of its step.
    SetHistory::Transaction made(history_, "NEW CLIP", UndoScope::of_clips());
    const auto id = engine_.clip_store().create(std::move(contents));
    made.relabel(clip_step_label("NEW", id));
    pending_dirty_ |= dirty_scenes;
    return id;
}

// ---------------------------------------------------------------------------
// The SONG CHAIN (issue #146)

void ViewModel::refresh_chain()
{
    const auto& c = engine_.chain();
    chain_.steps.resize(c.steps.size());
    for (std::size_t i = 0; i < c.steps.size(); ++i) {
        chain_.steps[i].step = c.steps[i];
        chain_.steps[i].bars = engine_.chain_step_bars(i);
    }
    chain_.loop = c.loop;
    chain_.version = engine_.chain_store().version();
    chain_scenes_ = scenes_.generation; // a scene edit from this side refreshes the scenes itself
}

std::uint32_t ViewModel::poll_chain(bool scenes_changed)
{
    // One integer read a frame; the steps are copied when the store moved,
    // and their lengths read again when the scenes changed (AUTO, a length).
    if (chain_polled_ && !scenes_changed && engine_.chain_store().version() == chain_.version &&
        chain_scenes_ == scenes_.generation) {
        return dirty_none;
    }
    const auto before_steps = chain_.steps;
    const bool before_loop = chain_.loop;
    const bool first = !chain_polled_;
    chain_polled_ = true;
    refresh_chain();
    return first || before_steps != chain_.steps || before_loop != chain_.loop ? dirty_chain : dirty_none;
}

engine::SongTimeline ViewModel::chain_timeline(std::size_t first, std::size_t count) const
{
    const std::span<const engine::ChainStep> steps(engine_.chain().steps);
    first = std::min(first, steps.size());
    auto t = engine_.timeline_after(steps.first(first));
    engine_.add_to_timeline(t, steps.subspan(first, std::min(count, steps.size() - first)));
    return t;
}

engine::SongTimeline ViewModel::scene_timeline(engine::SceneId scene, std::uint32_t bars) const
{
    auto t = engine_.timeline_after({});
    const engine::ChainStep step{engine::no_chain_step, scene, std::max<std::uint32_t>(1, bars), 1};
    engine_.add_to_timeline(t, {&step, 1});
    return t;
}

bool ViewModel::play_chain(std::size_t from_step)
{
    pending_dirty_ |= dirty_chain;
    return engine_.play_chain(from_step);
}

bool ViewModel::chain_jump(std::size_t step)
{
    pending_dirty_ |= dirty_chain;
    return engine_.chain_jump(step);
}

bool ViewModel::chain_next()
{
    pending_dirty_ |= dirty_chain;
    return engine_.chain_next();
}

bool ViewModel::chain_previous()
{
    pending_dirty_ |= dirty_chain;
    return engine_.chain_previous();
}

bool ViewModel::chain_resume()
{
    pending_dirty_ |= dirty_chain;
    return engine_.chain_resume();
}

std::size_t ViewModel::chain_steps_of(engine::SceneId scene) const noexcept
{
    return engine_.chain_steps_of(scene);
}

bool ViewModel::set_chain_loop(bool loop)
{
    SetHistory::Transaction step(history_, loop ? "CHAIN LOOP ON" : "CHAIN LOOP OFF", UndoScope::of_chain()); // issue #460
    const auto r = engine_.set_chain_loop(loop);
    refresh_chain();
    pending_dirty_ |= dirty_chain;
    return r.status == engine::ChainEditStatus::done || r.status == engine::ChainEditStatus::unchanged;
}

engine::ChainEditResult ViewModel::append_chain_step(engine::SceneId scene, std::uint32_t length, std::uint32_t repeat)
{
    SetHistory::Transaction step(history_, "+ STEP", UndoScope::of_chain()); // issue #460
    const auto r = engine_.append_chain_step(scene, length, repeat);
    step.relabel(scene_label(engine_, "+ STEP " + chain_step_number(r.index), scene));
    refresh_chain();
    pending_dirty_ |= dirty_chain;
    return r;
}

// Issue #147: editing at 400. Each edit: the engine's call, then the view's
// chain copied again. Issue #460: each a step of the set's UNDO, labelled by
// the step it changed ("STEP 03 LENGTH"); a merge key folds a drag (length,
// repeat) or a run of moves of one step.
#define PUN_CHAIN_EDIT(label, key, call)                                                                               \
    SetHistory::Transaction step(history_, label, UndoScope::of_chain(), key);                                         \
    const auto r = engine_.call;                                                                                       \
    refresh_chain();                                                                                                   \
    pending_dirty_ |= dirty_chain;                                                                                     \
    return r

namespace {

// A merge key for a step's edit, by its id (0: no such step).
std::uint64_t chain_step_key(const engine::Engine& eng, std::string_view what, std::size_t index)
{
    const auto& steps = eng.chain().steps;
    return index < steps.size() ? merge_key(what, steps[index].id) : 0;
}

// "STEP 03 LENGTH" for the step at index 2.
std::string chain_label(std::size_t index, std::string_view what)
{
    std::string label = "STEP " + chain_step_number(index);
    if (!what.empty()) {
        label += ' ';
        label += what;
    }
    return label;
}

} // namespace

engine::ChainEditResult ViewModel::insert_chain_step(std::size_t at, engine::SceneId scene)
{
    PUN_CHAIN_EDIT(scene_label(engine_, "+ STEP " + chain_step_number(std::min(at, engine_.chain().steps.size())), scene),
                   0, insert_chain_step(at, scene));
}

engine::ChainEditResult ViewModel::move_chain_step(std::size_t index, std::size_t to)
{
    PUN_CHAIN_EDIT("MOVE " + chain_label(index, {}), chain_step_key(engine_, "chain.move", index), move_chain_step(index, to));
}

engine::ChainEditResult ViewModel::set_chain_step_scene(std::size_t index, engine::SceneId scene)
{
    PUN_CHAIN_EDIT(scene_label(engine_, chain_label(index, "SCENE"), scene), 0, set_chain_step_scene(index, scene));
}

engine::ChainEditResult ViewModel::set_chain_step_length(std::size_t index, std::uint32_t length,
                                                         bool continues_gesture)
{
    PUN_CHAIN_EDIT(chain_label(index, "LENGTH"), chain_step_key(engine_, "chain.length", index),
                   set_chain_step_length(index, length, continues_gesture));
}

engine::ChainEditResult ViewModel::set_chain_step_repeat(std::size_t index, std::uint32_t repeat,
                                                         bool continues_gesture)
{
    PUN_CHAIN_EDIT(chain_label(index, "REPEAT"), chain_step_key(engine_, "chain.repeat", index),
                   set_chain_step_repeat(index, repeat, continues_gesture));
}

engine::ChainEditResult ViewModel::duplicate_chain_step(std::size_t index)
{
    PUN_CHAIN_EDIT("DUPLICATE " + chain_label(index, {}), 0, duplicate_chain_step(index));
}

engine::ChainEditResult ViewModel::delete_chain_step(std::size_t index)
{
    PUN_CHAIN_EDIT("DELETE " + chain_label(index, {}), 0, delete_chain_step(index));
}

#undef PUN_CHAIN_EDIT

} // namespace pun::ui
