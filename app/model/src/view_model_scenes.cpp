// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The view model's SCENES part (issue #88; ADR 0074, 0098-0100): the polled
// scenes, track clips and the grid's clips, and the scene commands.

#include <pun/ui/view_model.hpp>

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <span>

namespace pun::ui {

namespace {

constexpr double scene_clips_poll_ms = 250.0; // a CLIP BAR edit, a use: four times a second

bool same_track_clip(const engine::TrackClip& a, const engine::TrackClip& b) noexcept
{
    return a.playing == b.playing && a.pending == b.pending && a.scene == b.scene && a.pending_scene == b.pending_scene;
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
        r.undo = engine_.scene_history().undo_count(id);
        r.redo = engine_.scene_history().redo_count(id);
        rows.push_back(std::move(r));
    }
    scenes_.scenes = std::move(rows);
    scenes_.generation = store.generation();
    scenes_.deleted = engine_.deleted_scenes();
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
        const auto deleted = scenes_.deleted;
        refresh_scenes();
        dirty = !scenes_polled_ || before != scenes_.scenes || deleted != scenes_.deleted;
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

engine::SceneId ViewModel::create_scene(engine::SceneContents contents, std::size_t at)
{
    const auto id = engine_.create_scene(std::move(contents), at);
    refresh_scenes();
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes;
    return id;
}

engine::SceneId ViewModel::capture_scene()
{
    // What every track plays now (a pending launch counts: it is the track's
    // current clip, 0098's use).
    engine::SceneContents contents;
    contents.slots.assign(engine_.track_count(), engine::no_clip);
    for (std::size_t t = 0; t < contents.slots.size(); ++t) {
        contents.slots[t] = engine_.track_clip(t).current();
    }
    return create_scene(std::move(contents));
}

engine::SceneId ViewModel::duplicate_scene(engine::SceneId scene)
{
    // Until SCENES (#460) makes it a step: the SCENE modulators' values it
    // copies are not one either (their part is off the exemption list, #454).
    SetHistory::NotAStep not_yet(history_);
    const auto id = engine_.duplicate_scene(scene);
    refresh_scenes();
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes;
    return id;
}

bool ViewModel::delete_scene(engine::SceneId scene)
{
    const bool ok = engine_.delete_scene(scene);
    refresh_scenes();
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes;
    return ok;
}

engine::SceneId ViewModel::undo_delete_scene()
{
    const auto id = engine_.undo_delete_scene();
    refresh_scenes();
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes;
    return id;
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
    const auto to = direction < 0 ? at - 1 : at + 1;
    const bool ok = engine_.move_scene(scene, to);
    refresh_scenes();
    pending_dirty_ |= dirty_scenes;
    return ok;
}

engine::SceneEditResult ViewModel::edit_scene(engine::SceneId scene, engine::SceneContents contents,
                                              bool continues_gesture)
{
    const auto r = engine_.edit_scene(scene, std::move(contents), continues_gesture);
    refresh_scenes();
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes;
    return r;
}

engine::SceneEditResult ViewModel::set_scene_slot(engine::SceneId scene, std::size_t track, engine::ClipId clip)
{
    const auto r = engine_.set_scene_slot(scene, track, clip);
    refresh_scenes();
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes;
    return r;
}

engine::SceneEditResult ViewModel::undo_scene(engine::SceneId scene)
{
    const auto r = engine_.undo_scene(scene);
    refresh_scenes();
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes;
    return r;
}

engine::SceneEditResult ViewModel::redo_scene(engine::SceneId scene)
{
    const auto r = engine_.redo_scene(scene);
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
    // points the slot back when undone).
    SetHistory::Transaction step(history_, clip_step_label("LAUNCH Q", id), UndoScope::of_clips());
    const auto r = engine_.edit_scene_clip_contents(scene, track, std::move(contents));
    refresh_scenes();
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes | dirty_clip_bar;
    return r;
}

engine::ClipId ViewModel::create_clip(engine::ClipContents contents)
{
    // SCENES' clip list makes clips with its own UNDO until #460 makes them
    // steps; FROM SET calls it inside its copy's step (#461), which holds it.
    SetHistory::NotAStep not_yet(history_);
    const auto id = engine_.clip_store().create(std::move(contents));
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
    const auto r = engine_.set_chain_loop(loop);
    refresh_chain();
    pending_dirty_ |= dirty_chain;
    return r.status == engine::ChainEditStatus::done || r.status == engine::ChainEditStatus::unchanged;
}

engine::ChainEditResult ViewModel::append_chain_step(engine::SceneId scene, std::uint32_t length, std::uint32_t repeat)
{
    const auto r = engine_.append_chain_step(scene, length, repeat);
    refresh_chain();
    pending_dirty_ |= dirty_chain;
    return r;
}

// Issue #147: editing at 400. Each edit: the engine's call, then the view's
// chain copied again.
#define PUN_CHAIN_EDIT(call)                                                                                           \
    const auto r = engine_.call;                                                                                       \
    refresh_chain();                                                                                                   \
    pending_dirty_ |= dirty_chain;                                                                                     \
    return r

engine::ChainEditResult ViewModel::insert_chain_step(std::size_t at, engine::SceneId scene)
{
    PUN_CHAIN_EDIT(insert_chain_step(at, scene));
}

engine::ChainEditResult ViewModel::move_chain_step(std::size_t index, std::size_t to)
{
    PUN_CHAIN_EDIT(move_chain_step(index, to));
}

engine::ChainEditResult ViewModel::set_chain_step_scene(std::size_t index, engine::SceneId scene)
{
    PUN_CHAIN_EDIT(set_chain_step_scene(index, scene));
}

engine::ChainEditResult ViewModel::set_chain_step_length(std::size_t index, std::uint32_t length,
                                                         bool continues_gesture)
{
    PUN_CHAIN_EDIT(set_chain_step_length(index, length, continues_gesture));
}

engine::ChainEditResult ViewModel::set_chain_step_repeat(std::size_t index, std::uint32_t repeat,
                                                         bool continues_gesture)
{
    PUN_CHAIN_EDIT(set_chain_step_repeat(index, repeat, continues_gesture));
}

engine::ChainEditResult ViewModel::duplicate_chain_step(std::size_t index)
{
    PUN_CHAIN_EDIT(duplicate_chain_step(index));
}

engine::ChainEditResult ViewModel::delete_chain_step(std::size_t index)
{
    PUN_CHAIN_EDIT(delete_chain_step(index));
}

engine::ChainEditResult ViewModel::undo_chain()
{
    PUN_CHAIN_EDIT(undo_chain());
}

engine::ChainEditResult ViewModel::redo_chain()
{
    PUN_CHAIN_EDIT(redo_chain());
}

#undef PUN_CHAIN_EDIT

} // namespace pun::ui
