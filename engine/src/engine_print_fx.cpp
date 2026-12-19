// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// PRINT FX (issue #446, ADR 0469): a track's clip through its MIDI FX into a
// new clip that takes the clip's place on the track. The print is worked
// out on the control thread (midi_fx_print.hpp); the swap reaches the audio
// thread as a PrintClipCommand, landing at the clip's next loop start.

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <cmath>
#include <utility>

namespace pun::engine {

PrintFxResult Engine::print_midi_fx(std::size_t track, ClipId clip)
{
    PrintFxResult r;
    (void)drop_unused_copies();
    if (track >= track_count_ || track >= players_.size()) {
        return r;
    }
    const TrackClip tc = current_track_clip(track);
    const ClipId id = clip != no_clip ? clip : tc.current();
    const std::shared_ptr<const Clip> original = id != no_clip ? clip_store_.get(id) : nullptr;
    if (original == nullptr) {
        return r;
    }
    r.original = id;
    if (clip_recording(id)) {
        r.status = PrintFxStatus::recording;
        return r;
    }
    const MidiFxChainStatus chain = midi_fx_[track]->status();
    r.slots = midi_fx_print_slots(chain);
    if (r.slots == 0) {
        r.status = PrintFxStatus::nothing;
        return r;
    }

    MidiFxPrintSetup setup;
    const double tempo = tempo_bpm();
    setup.tempo_bpm = tempo > 0.0 ? tempo : set_tempo_bpm();
    setup.beats_per_bar = beats_per_bar();
    setup.bank = &mod_bank_;
    setup.track = track;
    setup.track_count = track_count_;
    // The clip's tick 0 on the grid where the print lands: playing, its next
    // loop start; else the next bar line (a launch's, or the transport's start).
    const double now_beat = grid_beat_position();
    setup.meter_beat = meter_beat();
    const double beats = static_cast<double>(original->beats());
    if (tc.playing == id && beats > 0.0) {
        const double loops = std::floor((now_beat - tc.origin_beat) / beats) + 1.0;
        setup.start_beat = tc.origin_beat + std::max(loops, 0.0) * beats;
    } else {
        const double bar = static_cast<double>(std::max<std::uint32_t>(setup.beats_per_bar, 1));
        const double from = static_cast<double>(setup.meter_beat);
        setup.start_beat = from + std::ceil((now_beat - from) / bar) * bar;
    }
    MidiFxPrint print = pun::engine::print_midi_fx(original->contents(), chain, setup);
    print.contents.name = original->name() + " PRINT";

    const ClipId printed = clip_store_.duplicate(id, std::move(print.contents));
    if (printed == no_clip) {
        r.status = PrintFxStatus::busy;
        return r;
    }
    // The track: its clip (playing or waiting) becomes the print where the
    // command lands; with the track not holding the clip, the effects go
    // OFF now.
    const bool held = tc.playing == id || tc.pending == id;
    if (held) {
        if (id > 0xFFFFFFu || printed > 0xFFFFFFu ||
            !push_command(Command::make_print_clip(static_cast<std::uint8_t>(track), id, printed,
                                                   static_cast<std::uint8_t>(r.slots)))) {
            (void)clip_store_.remove(printed);
            r.status = PrintFxStatus::busy;
            return r;
        }
        RepointControl& rc = repoint_controls_[track];
        rc.in_flight.push_back({++rc.sent, id, printed}); // one repoint, as the audio thread counts it
        r.waits = tc.playing == id;
    } else {
        for (std::size_t s = 0; s < midi_fx_slot_count; ++s) {
            if ((r.slots >> s & 1u) != 0) {
                (void)midi_fx_[track]->set_on(s, false);
            }
        }
    }
    // The scene slot: the scene the track plays the clip from (or waits to),
    // else the playing scene.
    SceneId scene = tc.playing == id ? tc.scene : tc.pending == id ? tc.pending_scene : no_scene;
    if (scene == no_scene) {
        scene = scene_launch_state().playing;
    }
    if (scene != no_scene && repoint_slot(scene, track, id, printed)) {
        r.scene = scene;
    }
    (void)clip_store_.set_print(printed, static_cast<std::uint32_t>(track), r.slots); // issue #459: its undo
    clip_history_.push_print(original, clip_store_.get(printed), track, r.scene, r.slots);
    plan_scene_tempos(); // issue #339: its keys
    bump_set_revision(set_change_channels);
    r.status = PrintFxStatus::done;
    r.printed = printed;
    r.passes = print.passes;
    r.modulated = print.modulated;
    return r;
}

// ---- audio thread ----------------------------------------------------------------

void Engine::print_command(const PrintClipCommand& c, std::int64_t now) noexcept
{
    const std::size_t track = c.track;
    if (track >= players_.size()) {
        return;
    }
    ClipPlayer& p = players_[track];
    if (p.print_waiting) {
        land_print(track, true, now); // one at a time: the earlier one lands now
    }
    if (p.repoint_count > 0) {
        try_repoint(track);
        if (p.repoint_count > 0) { // superseded, as a repoint supersedes one (repoint_command)
            p.repoints_done += p.repoint_count;
            p.repoint_count = 0;
        }
    }
    p.print_from = c.from;
    p.print_to = c.to;
    p.print_slots = c.slots;
    p.print_waiting = true;
    const bool holds = p.clip == p.print_from || (p.pending && p.pending_clip == p.print_from);
    if (!holds) {
        land_print(track, true, now); // nothing to wait for: the effects go OFF now
    }
    // Else play_clips() lands it: at the clip's next loop start while it
    // plays, at once otherwise.
}

void Engine::land_print(std::size_t track, bool swap, std::int64_t now) noexcept
{
    ClipPlayer& p = players_[track];
    if (!p.print_waiting) {
        return;
    }
    p.print_waiting = false;
    if (swap) {
        if (p.clip == p.print_from) {
            p.clip = p.print_to;
            p.version = 0; // versions start at 1: the sounding notes are checked against the print
        }
        if (p.pending && p.pending_clip == p.print_from) {
            p.pending_clip = p.print_to;
        }
        if (track < track_count_ && p.print_slots != 0) {
            midi_fx_[track]->switch_off(p.print_slots, midi_fx_time(now), midi_sinks_[track]);
        }
    }
    ++p.repoints_done;
    publish_track_clip(track);
}

} // namespace pun::engine
