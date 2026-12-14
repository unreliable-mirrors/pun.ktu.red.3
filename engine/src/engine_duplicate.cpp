// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// DUPLICATE a track (issue #232, ADR 0268; engine.hpp: duplicate_track).
// The control side copies the track's parts through the set paths (ADR
// 0215), its clips into new clips, its modulation assignments, and sends
// two join_track commands; the audio side (join_track_command) only moves
// a few fields of the clip players and settles the copy's muted channel.

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>

#include <cmath>
#include <map>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace pun::engine {

Engine::DuplicateTrackResult Engine::duplicate_track(std::size_t src, std::size_t dst)
{
    DuplicateTrackResult r;
    constexpr std::size_t command_tracks = VoicePositionEvent::track_mask + 1u; // JoinTrackCommand's 5 bits
    if (src >= track_count_ || dst >= track_count_ || src >= command_tracks || dst >= command_tracks) {
        r.error = DuplicateError::out_of_range;
        return r;
    }
    if (src == dst) {
        r.error = DuplicateError::same_track;
        return r;
    }
    if (rec_status(dst).phase != RecPhase::idle) {
        r.error = DuplicateError::dst_recording;
        return r;
    }
    bool sent = true;

    // What src holds, before anything of dst's changes (src itself never does).
    const SetTrack sound = capture_track(src);
    SetChannel channel = channel_set(src);
    channel.mute = true; // the copy starts MUTED (ADR 0268), not soloed
    channel.solo = false;
    TrackListen listen;
    {
        std::lock_guard lock(tracks_mutex_);
        listen.source = tracks_[src].source;
        listen.monitor = tracks_[src].monitor;
        listen.take_bars = tracks_[src].take_bars;
    }
    const TrackClip clip_now = current_track_clip(src);

    // dst as in a fresh set (its clip stops, its sound, channel, slots and
    // assignments go), then src's parts.
    sent = reset_track(dst) && sent;
    (void)restore_track(dst, sound);
    (void)restore_track_channel(dst, channel);
    (void)set_track_source(dst, listen.source);
    (void)set_track_monitor(dst, listen.monitor);
    {
        std::lock_guard lock(tracks_mutex_);
        if (tracks_[dst].take_bars != listen.take_bars) {
            tracks_[dst].take_bars = listen.take_bars;
            publish_tracks_locked();
        }
    }

    // The clips: one new clip per distinct clip of src's (scene slots
    // sharing one share its copy, as src's do).
    std::map<ClipId, ClipId> copies;
    const auto copy_of = [&](ClipId id) -> ClipId {
        if (id == no_clip) {
            return no_clip;
        }
        if (const auto it = copies.find(id); it != copies.end()) {
            return it->second;
        }
        const std::shared_ptr<const Clip> original = clip_store_.get(id);
        const ClipId copy = original != nullptr ? clip_store_.duplicate(id, original->contents()) : no_clip;
        copies.emplace(id, copy);
        r.clips_copied += copy != no_clip ? 1u : 0u;
        return copy;
    };
    for (const SceneId id : std::vector<SceneId>(scene_store_.order())) {
        const std::shared_ptr<const Scene> scene = scene_store_.get(id);
        if (scene == nullptr || src >= scene->slot_count() || dst >= scene->slot_count()) {
            continue;
        }
        const ClipId copy = copy_of(scene->slot(src));
        if (copy == no_clip) {
            continue;
        }
        SceneContents contents = scene->contents();
        contents.slots[dst] = copy;
        r.scene_slots += scene_store_.update(id, std::move(contents)) ? 1u : 0u;
    }

    plan_scene_tempos(); // issue #339: dst's clips' keys

    // In sync: dst joins src's clip (and its launch waiting), muted. The
    // playing join goes always: it also settles dst's muted channel.
    const ClipId playing = copy_of(clip_now.playing);
    const ClipId pending = copy_of(clip_now.pending);
    for (const ClipId c : {playing, pending}) {
        if (c != no_clip) {
            if (const auto copy = clip_store_.get(c)) {
                if (const std::vector<std::uint8_t> pitches = used_pitches(copy->contents()); !pitches.empty()) {
                    request_pitch_keys(dst, pitches);
                }
            }
        }
    }
    constexpr ClipId id_max = 0xFFFFFFu;
    const bool play_fits = clip_now.playing <= id_max && playing <= id_max;
    const bool pending_fits = clip_now.pending <= id_max && pending <= id_max;
    const auto s8 = static_cast<std::uint8_t>(src);
    const auto d8 = static_cast<std::uint8_t>(dst);
    sent = push_command(Command::make_join_track(s8, d8, play_fits ? clip_now.playing : no_clip,
                                                 play_fits ? playing : no_clip, false)) &&
           sent;
    if (clip_now.playing != no_clip || clip_now.pending != no_clip) {
        sent = (!pending_fits ||
                push_command(Command::make_join_track(s8, d8, clip_now.pending, pending, true))) &&
               sent;
    }
    r.playing = play_fits && playing != no_clip ? playing : (pending_fits ? pending : no_clip);

    // Modulation: each assignment to src (a per-track domain, not SEL) gets
    // one to dst while there is room. reset_track took dst's own away.
    const std::span<const ModAssignment> list = mod_bank_.assignments();
    const std::vector<ModAssignment> assignments(list.begin(), list.end());
    for (const ModAssignment& a : assignments) {
        if (a.follow_selected || a.target.track != src || !mod_domain_layout(a.target.domain).per_track) {
            continue;
        }
        ModAssignment copy = a;
        copy.target.track = d8;
        const ModResult result = assign_modulation(copy);
        if (result == ModResult::ok) {
            ++r.mod_copied;
        } else {
            sent = result != ModResult::queue_full && sent;
            r.mod_dropped.push_back(a);
        }
    }

    r.ok = sent;
    r.error = sent ? DuplicateError::none : DuplicateError::queue_full;
    return r;
}

// ---- the audio side ----------------------------------------------------------

void Engine::join_playing(std::size_t src, std::size_t dst, ClipId to, std::int64_t now) noexcept
{
    const ClipPlayer& s = players_[src];
    ClipPlayer& d = players_[dst];
    if (d.clip != no_clip) {
        const ClipId was = d.clip;
        stop_player(dst, d, was, now);
        post_launch(dst, was, ClipLaunchKind::stopped, LaunchQuantize::project, now);
    }
    if (d.pending) {
        d.pending = false;
        post_launch(dst, d.pending_clip, ClipLaunchKind::cancelled, LaunchQuantize::project, now);
    }
    d.follows = false;
    d.pending_cell = no_scene;
    // Where src is: its origin and next tick (so dst's next note on is
    // src's), its grid origin and scene. Its sounding notes stay its own;
    // dst's step is posted at its next frame.
    d.clip = to;
    d.started = s.started;
    d.version = 0; // versions start at 1: checked at once
    d.origin = s.origin;
    d.next_tick = s.next_tick;
    d.step = -1;
    d.origin_beat = s.origin_beat;
    d.scene = s.scene;
    post_launch(dst, to, ClipLaunchKind::started, LaunchQuantize::project, now);
}

void Engine::join_track_command(const JoinTrackCommand& c, std::int64_t now) noexcept
{
    const std::size_t src = c.src;
    const std::size_t dst = c.dst;
    if (src >= players_.size() || dst >= players_.size() || src == dst) {
        return;
    }
    const ClipPlayer& s = players_[src];
    const ClipId from = c.from;
    const ClipId to = c.to;
    // src holds `id` as `held` (its clip, or its pending one), counting a
    // repoint waiting for its clip (issue #39): the control side sent `to`'s
    // original as the repoint's target.
    const auto is = [&](ClipId held, ClipId id) {
        return held == id || (s.repoint_count > 0 && held == s.repoint_from && s.repoint_to == id);
    };
    const bool plays = from != no_clip && to != no_clip && is(s.clip, from);
    if (c.pending == 0) {
        if (channels_[dst].muted()) {
            // MUTED from the frame it joins: no fade from the gain it had.
            channels_[dst].prepare(static_cast<std::uint32_t>(std::llround(channel_smoothing_ms_ * sample_rate_ / 1000.0)));
        }
        if (plays) {
            join_playing(src, dst, to, now);
        }
    } else if (s.pending && is(s.pending_clip, from)) {
        ClipPlayer& d = players_[dst];
        if (to != no_clip || d.clip != no_clip) {
            if (d.pending) {
                post_launch(dst, d.pending_clip, ClipLaunchKind::cancelled, LaunchQuantize::project, now);
            }
            d.pending = true;
            d.pending_phase = s.pending_phase;
            d.pending_clip = to;
            d.pending_quantize = s.pending_quantize;
            d.follows = s.follows;
            d.pending_cell = s.pending_cell;
            post_launch(dst, to, ClipLaunchKind::pending, s.pending_quantize, now);
        }
    } else if (plays) {
        join_playing(src, dst, to, now); // the launch landed before this command
    }
    count_players();
}

} // namespace pun::engine
