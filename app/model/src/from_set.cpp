// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/from_set.hpp>

#include <pun/ui/fx_clipboard.hpp>
#include <pun/ui/midi_fx_row.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <utility>

namespace pun::ui {

namespace {

const engine::SetTrack& track_of(const engine::SetState& s, std::size_t t)
{
    static const engine::SetTrack none{};
    return t < s.tracks.size() ? s.tracks[t] : none;
}

const engine::SetChannel& channel_of(const engine::SetState& s, std::size_t t)
{
    static const engine::SetChannel none{};
    return t < s.channels.size() ? s.channels[t] : none;
}

const engine::SetClip* clip_of(const engine::SetState& s, engine::ClipId id)
{
    for (const auto& c : s.clips) {
        if (c.id == id) {
            return &c;
        }
    }
    return nullptr;
}

bool has_sound(const engine::SetSound& s) noexcept
{
    return s.audio != nullptr || s.osc.on() || !s.keymap.empty() || s.speech.on;
}

bool chain_empty(const engine::SetFxChain& c) noexcept
{
    return std::all_of(c.slots.begin(), c.slots.end(),
                       [](const engine::SetFxSlot& s) { return s.type == engine::EffectType::none; });
}

bool chain_empty(const engine::SetMidiFxChain& c) noexcept
{
    return std::all_of(c.slots.begin(), c.slots.end(),
                       [](const engine::SetMidiFxSlot& s) { return s.type == engine::MidiFxType::none; });
}

std::string upper(std::string s)
{
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return s;
}

std::string seconds_text(double seconds)
{
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f S", seconds);
    return buf;
}

// The positions (scene order) where the other set's track `track` holds `clip`.
std::vector<std::size_t> source_positions(const engine::SetState& s, std::size_t track, engine::ClipId clip)
{
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < s.scenes.size(); ++i) {
        const auto& slots = s.scenes[i].contents.slots;
        if (track < slots.size() && slots[track] == clip) {
            out.push_back(i);
        }
    }
    return out;
}

engine::ClipId slot_clip(const ViewModel::SceneRow& scene, std::size_t track) noexcept
{
    return track < scene.contents.slots.size() ? scene.contents.slots[track] : engine::no_clip;
}

// Removes the modulation pinned to the slots of `track`'s chain in `domain`
// that hold an effect (PASTE's rule, ADR 0270); what it removed.
std::vector<engine::ModAssignment> unpin(ViewModel& model, engine::ModDomain domain, std::size_t track,
                                         std::size_t slots)
{
    const auto bank = model.track_sound(track).modulators.assignments;
    std::vector<engine::ModAssignment> removed;
    for (std::size_t s = 0; s < slots; ++s) {
        auto pinned = slot_assignments(bank, domain, track, s);
        removed.insert(removed.end(), pinned.begin(), pinned.end());
    }
    remove_assignments(model, removed);
    return removed;
}

// The clips copied into `track`'s scene column: new clips, placed (ADR 0471;
// the header's rules). `replace`: the column becomes the copy's (a whole
// track), else only empty slots take one.
void copy_clips(ViewModel& model, const engine::SetState& source, std::size_t source_track,
                const std::vector<engine::ClipId>& clips, std::size_t track, bool replace, FromSetResult& r)
{
    std::map<engine::ClipId, engine::ClipId> made; // the other set's id: the new one
    std::vector<engine::ClipId> order;
    for (const auto id : clips) {
        const auto* c = clip_of(source, id);
        if (c == nullptr || made.count(id) != 0) {
            continue;
        }
        engine::ClipContents contents = c->contents; // never LINKED: a clip of its own
        const auto fresh = model.create_clip(std::move(contents));
        if (fresh == engine::no_clip) {
            continue;
        }
        made[id] = fresh;
        order.push_back(id);
        r.undo.made.push_back(fresh);
    }
    r.clips_copied = order.size();

    const auto scenes = model.scenes().scenes; // a copy: set_scene_slot refreshes the view
    std::vector<engine::ClipId> target(scenes.size(), engine::no_clip);
    if (!replace) {
        for (std::size_t i = 0; i < scenes.size(); ++i) {
            target[i] = slot_clip(scenes[i], track);
        }
    }
    std::vector<bool> taken(scenes.size(), false); // a slot this copy filled
    std::map<engine::ClipId, bool> placed;
    for (const auto id : order) {
        for (const auto p : source_positions(source, source_track, id)) {
            if (p < target.size() && target[p] == engine::no_clip) {
                target[p] = made[id];
                taken[p] = true;
                placed[id] = true;
            }
        }
    }
    for (const auto id : order) {
        if (placed[id]) {
            continue;
        }
        for (std::size_t i = 0; i < target.size(); ++i) {
            if (target[i] == engine::no_clip) {
                target[i] = made[id];
                taken[i] = true;
                placed[id] = true;
                break;
            }
        }
    }
    for (const auto id : order) {
        r.clips_placed += placed[id] ? 1u : 0u;
    }
    for (std::size_t i = 0; i < scenes.size(); ++i) {
        const auto before = slot_clip(scenes[i], track);
        if (target[i] == before) {
            continue;
        }
        if (model.set_scene_slot(scenes[i].id, track, target[i])) {
            r.undo.slots.push_back({scenes[i].id, before, target[i]});
        } else if (taken[i]) {
            r.clips_placed = r.clips_placed > 0 ? r.clips_placed - 1 : 0;
        }
    }
}

} // namespace

// ---------------------------------------------------------------------------
// The outline

const FromSetTrack* FromSetOutline::find(std::size_t track) const noexcept
{
    for (const auto& t : tracks) {
        if (t.track == track) {
            return &t;
        }
    }
    return nullptr;
}

FromSetSound from_set_sound(const engine::SetSound& sound, const FromSetAudio& audio)
{
    FromSetSound s;
    if (sound.osc.on()) {
        s.kind = FromSetSoundKind::osc;
        s.label = std::string(osc_wave_name(sound.osc.wave));
    } else if (sound.speech.on) {
        s.kind = FromSetSoundKind::speech;
        const auto& voice = sound.speech.voice;
        const auto slash = voice.rfind('/');
        s.label = "SPEECH " + upper(slash == std::string::npos ? voice : voice.substr(slash + 1));
    } else if (!sound.keymap.empty() || audio.zones > 0) {
        s.kind = FromSetSoundKind::keymap;
        const auto zones = std::max(sound.keymap.size(), audio.zones);
        s.label = "KEYMAP " + std::to_string(zones) + (zones == 1 ? " ZONE" : " ZONES");
    } else if (sound.audio != nullptr || audio.sample) {
        s.kind = FromSetSoundKind::sample;
        double seconds = 0.0;
        if (sound.audio != nullptr && sound.audio->sample_rate() > 0.0) {
            seconds = static_cast<double>(sound.audio->frames()) / sound.audio->sample_rate();
        } else if (audio.frames > 0 && audio.sample_rate > 0.0) {
            seconds = static_cast<double>(audio.frames) / audio.sample_rate;
        }
        s.label = seconds > 0.0 ? "SAMPLE " + seconds_text(seconds) : "SAMPLE";
    }
    return s;
}

std::vector<engine::ClipId> from_set_column_clips(const engine::SetState& state, std::size_t track)
{
    std::vector<engine::ClipId> out;
    for (const auto& scene : state.scenes) {
        const auto& slots = scene.contents.slots;
        if (track < slots.size() && slots[track] != engine::no_clip && clip_of(state, slots[track]) != nullptr &&
            std::find(out.begin(), out.end(), slots[track]) == out.end()) {
            out.push_back(slots[track]);
        }
    }
    return out;
}

FromSetOutline from_set_outline(std::string name, const engine::SetState& state,
                                std::span<const std::array<FromSetAudio, 2>> audio)
{
    FromSetOutline o;
    o.name = std::move(name);
    o.tempo_bpm = state.transport.tempo_bpm;
    o.beats_per_bar = state.transport.beats_per_bar;
    const auto make = [&](std::size_t track, std::size_t number, std::string track_name, std::uint32_t colour) {
        FromSetTrack t;
        t.track = track;
        t.number = number;
        t.name = track_name.empty() ? "TRACK " + track_number(number - 1) : std::move(track_name);
        t.colour = static_cast<std::uint8_t>(colour % tracks::colours);
        const auto& st = track_of(state, track);
        static const std::array<FromSetAudio, 2> none{};
        const auto& a = track < audio.size() ? audio[track] : none;
        t.sounds = {from_set_sound(st.a, a[0]), from_set_sound(st.b, a[1])};
        const auto& ch = channel_of(state, track);
        for (const auto& s : ch.fx.slots) {
            if (s.type != engine::EffectType::none) {
                t.track_fx.push_back(track_fx_name(s.type));
            }
        }
        for (const auto& s : ch.midi_fx.slots) {
            if (s.type != engine::MidiFxType::none) {
                t.midi_fx.push_back(midi_fx_name(s.type));
            }
        }
        for (const auto id : from_set_column_clips(state, track)) {
            const auto* c = clip_of(state, id);
            FromSetClip fc;
            fc.id = id;
            fc.name = c->contents.name;
            fc.beats = c->contents.beats;
            fc.bars = engine::bars_holding(c->contents.beats, state.transport.beats_per_bar);
            fc.notes = c->contents.notes;
            fc.text = c->contents.text;
            t.clips.push_back(std::move(fc));
        }
        return t;
    };
    if (state.row.present) {
        for (const auto& r : state.row.tracks) {
            if (r.track < max_tracks) {
                o.tracks.push_back(make(r.track, o.tracks.size() + 1, r.name, r.colour));
            }
        }
    } else {
        for (std::size_t t = 0; t < max_tracks; ++t) {
            auto made = make(t, o.tracks.size() + 1, {}, static_cast<std::uint32_t>(o.tracks.size()));
            const bool holds = made.sounds[0].kind != FromSetSoundKind::none ||
                               made.sounds[1].kind != FromSetSoundKind::none || !made.track_fx.empty() ||
                               !made.midi_fx.empty() || !made.clips.empty();
            if (holds) {
                o.tracks.push_back(std::move(made));
            }
        }
    }
    return o;
}

// ---------------------------------------------------------------------------
// Copying

bool from_set_track_empty(const ViewModel& model, std::size_t track)
{
    if (track >= max_tracks) {
        return false;
    }
    const auto now = model.track_sound(track);
    if (has_sound(now.track.a) || has_sound(now.track.b) || !chain_empty(now.channel.fx) ||
        !chain_empty(now.channel.midi_fx)) {
        return false;
    }
    const auto& view = model.scenes();
    if (view.tracks[track].current() != engine::no_clip) {
        return false;
    }
    return std::none_of(view.scenes.begin(), view.scenes.end(),
                        [&](const ViewModel::SceneRow& s) { return slot_clip(s, track) != engine::no_clip; });
}

FromSetResult copy_from_set(ViewModel& model, TrackList& row, const engine::SetState& source,
                            const FromSetRequest& request)
{
    FromSetResult r;
    const auto refuse = [&](FromSetRefusal why) {
        r.refusal = why;
        return r;
    };
    const std::size_t t = request.source_track;
    if (t >= max_tracks) {
        return refuse(FromSetRefusal::no_source);
    }
    const auto& src_track = track_of(source, t);
    const auto& src_channel = channel_of(source, t);
    const auto column = from_set_column_clips(source, t);

    // What there is to copy.
    switch (request.part) {
    case FromSetPart::track:
        if (!has_sound(src_track.a) && !has_sound(src_track.b) && chain_empty(src_channel.fx) &&
            chain_empty(src_channel.midi_fx) && column.empty()) {
            return refuse(FromSetRefusal::nothing);
        }
        break;
    case FromSetPart::sound:
        if (!has_sound(src_track.a) && !has_sound(src_track.b)) {
            return refuse(FromSetRefusal::nothing);
        }
        break;
    case FromSetPart::track_fx:
        if (chain_empty(src_channel.fx)) {
            return refuse(FromSetRefusal::nothing);
        }
        break;
    case FromSetPart::midi_fx:
        if (chain_empty(src_channel.midi_fx)) {
            return refuse(FromSetRefusal::nothing);
        }
        break;
    case FromSetPart::clip:
        if (clip_of(source, request.clip) == nullptr) {
            return refuse(FromSetRefusal::no_source);
        }
        break;
    case FromSetPart::clips:
        if (column.empty()) {
            return refuse(FromSetRefusal::nothing);
        }
        break;
    }

    // Where it goes.
    const std::size_t track_count = row.capacity();
    const std::size_t selected = model.state().selected;
    std::size_t dst = 0;
    bool added = false;
    if (request.into) {
        dst = *request.into;
        if (dst >= track_count) {
            return refuse(FromSetRefusal::out_of_range);
        }
        if (request.part == FromSetPart::track) {
            if (!row.position_of(dst)) {
                added = true; // a free track
            } else if (!request.confirm && !from_set_track_empty(model, dst)) {
                r.track = dst;
                return refuse(FromSetRefusal::used);
            }
        } else if (!row.position_of(dst)) {
            return refuse(FromSetRefusal::out_of_range); // not on the row
        }
    } else if (request.part == FromSetPart::track) {
        if (selected < track_count && row.position_of(selected) && from_set_track_empty(model, selected)) {
            dst = selected;
        } else if (const auto free = row.free_track()) {
            dst = *free;
            added = true;
        } else {
            return refuse(FromSetRefusal::no_free_track);
        }
    } else {
        if (selected >= track_count) {
            return refuse(FromSetRefusal::out_of_range);
        }
        dst = selected;
    }

    r.track = dst;
    FromSetUndo& u = r.undo;
    u.part = request.part;
    u.track = dst;
    u.added = added;
    u.before = model.track_sound(dst);
    u.before_name = row.custom_name(dst);
    u.before_colour = row.colour(dst);

    bool ok = true;
    if (added) {
        ok = model.new_track(dst) && ok; // clean, as + ADD makes it
        (void)row.enable(dst);
    }
    const auto replace_chains = [&](bool fx, bool midi) {
        if (fx) {
            auto un = unpin(model, engine::ModDomain::track_fx, dst, engine::fx_slot_count);
            u.unpinned.insert(u.unpinned.end(), un.begin(), un.end());
        }
        if (midi) {
            auto un = unpin(model, engine::ModDomain::midi_fx, dst, engine::midi_fx_slot_count);
            u.unpinned.insert(u.unpinned.end(), un.begin(), un.end());
        }
    };
    switch (request.part) {
    case FromSetPart::track: {
        replace_chains(true, true);
        auto now = model.track_sound(dst);
        engine::SetChannel channel = src_channel;
        channel.mute = now.channel.mute; // this track's
        channel.solo = now.channel.solo;
        now.track = src_track;
        now.channel = channel;
        ok = model.apply_track_sound(dst, now) && ok;
        ok = model.apply_track_channel(dst, channel) && ok;
        const engine::SetRowTrack* entry = nullptr;
        for (const auto& e : source.row.tracks) {
            if (e.track == t) {
                entry = &e;
            }
        }
        row.rename(dst, entry != nullptr ? entry->name : std::string{});
        if (entry != nullptr) {
            row.set_colour(dst, static_cast<std::uint8_t>(entry->colour % tracks::colours));
        }
        copy_clips(model, source, t, column, dst, true, r);
        break;
    }
    case FromSetPart::sound: {
        auto now = model.track_sound(dst);
        now.track = src_track;
        ok = model.apply_track_sound(dst, now) && ok;
        break;
    }
    case FromSetPart::track_fx: {
        replace_chains(true, false);
        auto channel = model.track_sound(dst).channel;
        channel.fx = src_channel.fx;
        ok = model.apply_track_channel(dst, channel) && ok;
        break;
    }
    case FromSetPart::midi_fx: {
        replace_chains(false, true);
        auto channel = model.track_sound(dst).channel;
        channel.midi_fx = src_channel.midi_fx;
        ok = model.apply_track_channel(dst, channel) && ok;
        break;
    }
    case FromSetPart::clip: copy_clips(model, source, t, {request.clip}, dst, false, r); break;
    case FromSetPart::clips: copy_clips(model, source, t, column, dst, false, r); break;
    }
    r.ok = ok;
    r.refusal = ok ? FromSetRefusal::none : FromSetRefusal::engine;
    return r;
}

bool undo_from_set(ViewModel& model, TrackList& row, const FromSetUndo& u)
{
    bool ok = true;
    for (auto it = u.slots.rbegin(); it != u.slots.rend(); ++it) {
        const auto* scene = model.scenes().find(it->scene);
        if (scene != nullptr && slot_clip(*scene, u.track) == it->put) {
            (void)model.set_scene_slot(it->scene, u.track, it->before);
        }
    }
    if (u.added) {
        ok = model.delete_track(u.track) && ok;
        if (const auto pos = row.position_of(u.track)) {
            (void)row.remove(*pos);
        }
    } else {
        auto now = model.track_sound(u.track);
        switch (u.part) {
        case FromSetPart::track: {
            engine::SetChannel channel = u.before.channel;
            channel.mute = now.channel.mute;
            channel.solo = now.channel.solo;
            now.track = u.before.track;
            now.channel = channel;
            ok = model.apply_track_sound(u.track, now) && ok;
            ok = model.apply_track_channel(u.track, channel) && ok;
            row.rename(u.track, u.before_name);
            row.set_colour(u.track, u.before_colour);
            break;
        }
        case FromSetPart::sound:
            now.track = u.before.track;
            ok = model.apply_track_sound(u.track, now) && ok;
            break;
        case FromSetPart::track_fx:
            now.channel.fx = u.before.channel.fx;
            ok = model.apply_track_channel(u.track, now.channel) && ok;
            break;
        case FromSetPart::midi_fx:
            now.channel.midi_fx = u.before.channel.midi_fx;
            ok = model.apply_track_channel(u.track, now.channel) && ok;
            break;
        case FromSetPart::clip:
        case FromSetPart::clips: break;
        }
    }
    for (const auto id : u.made) {
        (void)model.remove_unused_clip(id);
    }
    if (!u.unpinned.empty()) {
        (void)make_assignments(model, u.unpinned);
    }
    return ok;
}

// ---------------------------------------------------------------------------
// Notes

std::string from_set_refusal_note(FromSetRefusal refusal, const std::string& track_name)
{
    switch (refusal) {
    case FromSetRefusal::none: return {};
    case FromSetRefusal::no_source: return "NOT IN THAT SET";
    case FromSetRefusal::nothing: return "NOTHING TO COPY";
    case FromSetRefusal::no_free_track: return "16 TRACKS IN USE";
    case FromSetRefusal::used: return track_name + " IS IN USE: COPY AGAIN TO REPLACE IT";
    case FromSetRefusal::out_of_range: return "NO TRACK TO COPY INTO";
    case FromSetRefusal::engine: return "COPY NOT COMPLETE: TRY AGAIN";
    }
    return {};
}

std::string from_set_note(const FromSetRequest& request, const FromSetResult& result, const std::string& source_name,
                          const std::string& track_name)
{
    if (!result.ok) {
        return from_set_refusal_note(result.refusal, track_name);
    }
    std::string note;
    switch (request.part) {
    case FromSetPart::track: note = source_name + " COPIED TO " + track_name; break;
    case FromSetPart::sound: note = "SOUND OF " + source_name + " COPIED"; break;
    case FromSetPart::track_fx: note = "TRACK FX OF " + source_name + " COPIED"; break;
    case FromSetPart::midi_fx: note = "MIDI FX OF " + source_name + " COPIED"; break;
    case FromSetPart::clip: note = source_name + " COPIED"; break;
    case FromSetPart::clips:
        note = std::to_string(result.clips_copied) + (result.clips_copied == 1 ? " CLIP COPIED" : " CLIPS COPIED");
        break;
    }
    if (result.clips_copied > result.clips_placed) {
        note += " · " + std::to_string(result.clips_copied - result.clips_placed) + " NOT IN A SCENE";
    }
    return note;
}

} // namespace pun::ui
