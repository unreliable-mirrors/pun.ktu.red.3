// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/set_history.hpp>

#include <pun/engine/engine.hpp>
#include <pun/ui/master_tab.hpp>
#include <pun/ui/tracks_row.hpp>

#include <algorithm>
#include <cassert>
#include <chrono>
#include <iterator>
#include <utility>

namespace pun::ui {

namespace {

// The parts `from` has that `into` hasn't yet.
void fill(SetParts& into, const SetParts& from)
{
    if (!into.transport && from.transport) {
        into.transport = from.transport;
    }
    if (!into.master && from.master) {
        into.master = from.master;
    }
    if (!into.spectrum && from.spectrum) {
        into.spectrum = from.spectrum;
    }
    for (const SetParts::Channel& c : from.channels) { // issue #452
        const auto at = std::lower_bound(into.channels.begin(), into.channels.end(), c.track,
                                         [](const SetParts::Channel& a, std::size_t t) { return a.track < t; });
        if (at == into.channels.end() || at->track != c.track) {
            into.channels.insert(at, c);
        }
    }
    if (!into.modulators && from.modulators) {
        into.modulators = from.modulators;
    }
    for (const auto& t : from.tracks) { // issue #455
        const auto at = std::ranges::lower_bound(into.tracks, t.first, {}, &std::pair<std::size_t, engine::SetTrack>::first);
        if (at == into.tracks.end() || at->first != t.first) {
            into.tracks.insert(at, t);
        }
    }
    if (!into.clips && from.clips) { // issue #459
        into.clips = from.clips;
    }
    if (!into.scenes && from.scenes) { // issue #460
        into.scenes = from.scenes;
    }
    if (!into.chain && from.chain) {
        into.chain = from.chain;
    }
    if (!into.row && from.row) { // issue #458
        into.row = from.row;
    }
}

// Issue #458: the TRACKS row as it is now.
engine::SetRow row_now(const TrackList& list)
{
    engine::SetRow r;
    r.present = true;
    for (std::size_t p = 0; p < list.count(); ++p) {
        const std::size_t t = list.engine_track(p);
        r.tracks.push_back({static_cast<std::uint32_t>(t), list.custom_name(t), list.colour(t)});
    }
    return r;
}

// Issue #458: the row (as it is now) takes what a step changed, from `from`
// to `to`: a track put on or taken off, the order of the tracks both sides
// hold, a name, a colour; the rest stays as it is now (a track a selection
// put on the row since stays).
void restore_row(TrackList& list, const engine::SetRow& to, const engine::SetRow& from)
{
    const auto in = [](const engine::SetRow& r, std::size_t t) -> const engine::SetRowTrack* {
        for (const engine::SetRowTrack& x : r.tracks) {
            if (x.track == t) {
                return &x;
            }
        }
        return nullptr;
    };
    std::vector<std::size_t> order = list.order();
    for (const engine::SetRowTrack& f : from.tracks) {
        if (in(to, f.track) == nullptr) {
            std::erase(order, std::size_t{f.track}); // taken off
        }
    }
    for (std::size_t i = 0; i < to.tracks.size(); ++i) {
        const std::size_t t = to.tracks[i].track;
        if (in(from, t) == nullptr && std::ranges::find(order, t) == order.end()) {
            order.insert(order.begin() + static_cast<std::ptrdiff_t>(std::min(i, order.size())), t); // put on
        }
    }
    // The order, when the step changed it (a MOVE): the tracks both sides
    // hold, in another order.
    std::vector<std::size_t> common_to;
    std::vector<std::size_t> common_from;
    for (const engine::SetRowTrack& x : to.tracks) {
        if (in(from, x.track) != nullptr) {
            common_to.push_back(x.track);
        }
    }
    for (const engine::SetRowTrack& x : from.tracks) {
        if (in(to, x.track) != nullptr) {
            common_from.push_back(x.track);
        }
    }
    if (common_to != common_from) {
        const auto place_in_to = [&to](std::size_t t) {
            for (std::size_t i = 0; i < to.tracks.size(); ++i) {
                if (to.tracks[i].track == t) {
                    return i;
                }
            }
            return to.tracks.size();
        };
        std::vector<std::size_t> places;
        std::vector<std::size_t> in_order;
        for (std::size_t i = 0; i < order.size(); ++i) {
            if (in(to, order[i]) != nullptr) {
                places.push_back(i);
                in_order.push_back(order[i]);
            }
        }
        std::ranges::stable_sort(in_order, {}, place_in_to);
        for (std::size_t k = 0; k < places.size(); ++k) {
            order[places[k]] = in_order[k];
        }
    }
    list.set_order(order);
    for (const engine::SetRowTrack& x : to.tracks) {
        const engine::SetRowTrack* f = in(from, x.track);
        if (f == nullptr || f->name != x.name) {
            list.rename(x.track, x.name);
        }
        if (f == nullptr || f->colour != x.colour) {
            list.set_colour(x.track, static_cast<std::uint8_t>(x.colour % tracks::colours));
        }
    }
}

// Issue #460: the scenes as they should be after a step is applied: those
// it changed (from `from` to `to`) as in `to`, the others as they are now.
// A scene `to` hasn't is taken out; one only `to` has comes back at its
// place in `to`; the order is `to`'s when the step changed it.
engine::ScenesPart wanted_scenes(engine::ScenesPart want, const engine::ScenesPart& to, const engine::ScenesPart& from)
{
    const auto same_version = [](const std::shared_ptr<const engine::Scene>* a, const std::shared_ptr<const engine::Scene>* b) {
        if (a == nullptr || b == nullptr) {
            return a == b;
        }
        return a->get() == b->get() || (*a)->contents() == (*b)->contents();
    };
    const auto place_in = [](const engine::ScenesPart& p, engine::SceneId id) {
        for (std::size_t i = 0; i < p.scenes.size(); ++i) {
            if (p.scenes[i]->id() == id) {
                return i;
            }
        }
        return p.scenes.size();
    };
    std::vector<engine::SceneId> ids;
    for (const auto& s : from.scenes) {
        ids.push_back(s->id());
    }
    for (const auto& s : to.scenes) {
        ids.push_back(s->id());
    }
    std::ranges::sort(ids);
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    for (const engine::SceneId id : ids) {
        const auto* t = to.find(id);
        const auto* f = from.find(id);
        if (same_version(t, f)) {
            continue; // not this step's
        }
        const std::size_t at = place_in(want, id);
        if (t == nullptr) {
            if (at < want.scenes.size()) {
                want.scenes.erase(want.scenes.begin() + static_cast<std::ptrdiff_t>(at));
            }
        } else if (at < want.scenes.size()) {
            want.scenes[at] = *t;
        } else {
            const std::size_t place = std::min(place_in(to, id), want.scenes.size());
            want.scenes.insert(want.scenes.begin() + static_cast<std::ptrdiff_t>(place), *t);
        }
    }
    // The order, when the step changed it: the scenes both sides hold in
    // another order (a MOVE).
    std::vector<engine::SceneId> common_to;
    std::vector<engine::SceneId> common_from;
    for (const auto& s : to.scenes) {
        if (from.find(s->id()) != nullptr) {
            common_to.push_back(s->id());
        }
    }
    for (const auto& s : from.scenes) {
        if (to.find(s->id()) != nullptr) {
            common_from.push_back(s->id());
        }
    }
    if (common_to != common_from) {
        // The places of `to`'s scenes, filled in `to`'s order.
        std::vector<std::size_t> places;
        std::vector<std::shared_ptr<const engine::Scene>> in_order;
        for (std::size_t i = 0; i < want.scenes.size(); ++i) {
            if (to.find(want.scenes[i]->id()) != nullptr) {
                places.push_back(i);
                in_order.push_back(want.scenes[i]);
            }
        }
        std::ranges::stable_sort(in_order, {}, [&](const std::shared_ptr<const engine::Scene>& s) {
            return place_in(to, s->id());
        });
        for (std::size_t k = 0; k < places.size(); ++k) {
            want.scenes[places[k]] = in_order[k];
        }
    }
    return want;
}

// Issue #455: the fields of a track's instrument the step changed (from
// `from` to `to`) set on `want` (the track as it is now); the others stay as
// they are (a take that landed since, outside any step, stays).
template <class T, class M>
void take_changed(T& want, const T& to, const T& from, M T::*field)
{
    T probe = from;
    probe.*field = to.*field;
    if (!(probe == from)) {
        want.*field = to.*field;
    }
}

engine::SetSound changed_sound(engine::SetSound want, const engine::SetSound& to, const engine::SetSound& from)
{
    using S = engine::SetSound;
    take_changed(want, to, from, &S::audio);
    take_changed(want, to, from, &S::shaped);
    take_changed(want, to, from, &S::shape);
    take_changed(want, to, from, &S::loop);
    take_changed(want, to, from, &S::root_key);
    take_changed(want, to, from, &S::fine_tune_cents);
    take_changed(want, to, from, &S::root_by_hand);
    take_changed(want, to, from, &S::hand_pitch);
    take_changed(want, to, from, &S::hand_semitones);
    take_changed(want, to, from, &S::osc);
    take_changed(want, to, from, &S::slices);
    take_changed(want, to, from, &S::keymap);
    take_changed(want, to, from, &S::speech);
    take_changed(want, to, from, &S::speech_renders);
    take_changed(want, to, from, &S::speech_controls);
    return want;
}

engine::SetTrack changed_track(engine::SetTrack want, const engine::SetTrack& to, const engine::SetTrack& from)
{
    using T = engine::SetTrack;
    want.a = changed_sound(std::move(want.a), to.a, from.a);
    want.b = changed_sound(std::move(want.b), to.b, from.b);
    take_changed(want, to, from, &T::amp);
    take_changed(want, to, from, &T::filter);
    take_changed(want, to, from, &T::fm);
    take_changed(want, to, from, &T::pitch_env);
    take_changed(want, to, from, &T::resampler);
    take_changed(want, to, from, &T::may_play_uncached);
    take_changed(want, to, from, &T::direction);
    take_changed(want, to, from, &T::b_direction);
    take_changed(want, to, from, &T::tape);
    take_changed(want, to, from, &T::tape_b);
    take_changed(want, to, from, &T::b_offset_semitones);
    take_changed(want, to, from, &T::balance);
    return want;
}

// The audio a track's instrument holds (its sounds' and their keymaps').
void audio_of(const engine::SetTrack& t, std::vector<const engine::Sample*>& out)
{
    for (const engine::SetSound* s : {&t.a, &t.b}) {
        if (s->audio != nullptr) {
            out.push_back(s->audio.get());
        }
        for (const auto& z : s->keymap) {
            if (z.sample != nullptr) {
                out.push_back(z.sample.get());
            }
        }
    }
}

// Issue #455: the bytes of audio one side holds that the other doesn't (a
// sound replaced or removed): what the step keeps alive.
std::size_t kept_audio(const SetParts& before, const SetParts& after)
{
    std::vector<const engine::Sample*> b;
    std::vector<const engine::Sample*> a;
    for (const auto& t : before.tracks) {
        audio_of(t.second, b);
    }
    for (const auto& t : after.tracks) {
        audio_of(t.second, a);
    }
    std::ranges::sort(b);
    std::ranges::sort(a);
    b.erase(std::unique(b.begin(), b.end()), b.end());
    a.erase(std::unique(a.begin(), a.end()), a.end());
    std::vector<const engine::Sample*> only;
    std::ranges::set_symmetric_difference(b, a, std::back_inserter(only));
    std::size_t bytes = 0;
    for (const engine::Sample* s : only) {
        bytes += static_cast<std::size_t>(std::max<std::int64_t>(0, s->frames())) * s->channel_count() * sizeof(float);
    }
    return bytes;
}

// Issue #452: `want` (the channel now) takes the fields this step changed
// (`from` -> `to`) from `to`; the others stay as they are now. MUTE / SOLO
// are played live (ADR 0477 item 6): never put back.
void take_changed(engine::SetChannel& want, const engine::SetChannel& to, const engine::SetChannel& from)
{
    if (to.level_db != from.level_db) {
        want.level_db = to.level_db;
    }
    if (to.pan != from.pan) {
        want.pan = to.pan;
    }
    if (to.vari != from.vari) {
        want.vari = to.vari;
    }
    if (to.comp.on != from.comp.on) {
        want.comp.on = to.comp.on;
    }
    if (to.comp.auto_makeup != from.comp.auto_makeup) {
        want.comp.auto_makeup = to.comp.auto_makeup;
    }
    for (std::size_t i = 0; i < to.comp.params.size(); ++i) {
        if (to.comp.params[i] != from.comp.params[i]) {
            want.comp.params[i] = to.comp.params[i];
        }
    }
    for (std::size_t s = 0; s < to.fx.slots.size(); ++s) {
        if (!(to.fx.slots[s] == from.fx.slots[s])) {
            want.fx.slots[s] = to.fx.slots[s];
        }
    }
    if (to.fx.bypass != from.fx.bypass) {
        want.fx.bypass = to.fx.bypass;
    }
    for (std::size_t s = 0; s < to.midi_fx.slots.size(); ++s) {
        if (!(to.midi_fx.slots[s] == from.midi_fx.slots[s])) {
            want.midi_fx.slots[s] = to.midi_fx.slots[s];
        }
    }
    if (to.midi_fx.bypass != from.midi_fx.bypass) {
        want.midi_fx.bypass = to.midi_fx.bypass;
    }
}

} // namespace

std::string track_undo_label(std::string_view what, std::size_t track)
{
    const std::size_t n = track + 1;
    std::string s(what);
    s += ' ';
    if (n < 10) {
        s += '0';
    }
    s += std::to_string(n);
    return s;
}

std::string sound_undo_label(std::string_view what, std::size_t track, engine::SoundSlot slot)
{
    return track_undo_label(what, track) + (slot == engine::SoundSlot::b ? " B" : " A");
}

std::uint32_t UndoScope::changes() const noexcept
{
    return (transport ? engine::set_change_transport : 0u) | (master ? engine::set_change_master : 0u) |
           (spectrum ? set_change_spectrum : 0u) | (modulators ? engine::set_change_modulators : 0u) |
           (tracks != 0 ? engine::set_change_tracks : 0u) | (channels != 0 ? engine::set_change_channels : 0u) |
           (clips ? engine::set_change_clips : 0u) | (scenes ? engine::set_change_scenes : 0u) |
           (chain ? engine::set_change_chain : 0u) | (row ? set_change_row : 0u);
}

UndoScope& UndoScope::operator|=(const UndoScope& other) noexcept
{
    transport = transport || other.transport;
    master = master || other.master;
    spectrum = spectrum || other.spectrum;
    channels |= other.channels;
    modulators = modulators || other.modulators;
    tracks |= other.tracks;
    clips = clips || other.clips;
    scenes = scenes || other.scenes;
    chain = chain || other.chain;
    row = row || other.row;
    return *this;
}

// ---------------------------------------------------------------------------

SetHistory::SetHistory(engine::Engine& engine)
    : engine_(engine), on_violation_([](const Violation& v) {
          // Debug builds stop here: a set edit that isn't a step (wrap it in
          // a SetHistory::Transaction), or one that changed more than its
          // scope says (ADR 0477 item 11).
          assert(v.changes == 0 && "a set change outside an undo step (ADR 0477)");
          (void)v;
      })
{
}

void SetHistory::attach(TrackList* row, SpectrumOverlay* overlay)
{
    row_ = row;
    overlay_ = overlay;
    row_serial_ = row_ != nullptr ? row_->serial() : 0u;
    overlay_serial_ = overlay_ != nullptr ? overlay_->serial() : 0u;
}

void SetHistory::set_clock(Clock clock) { clock_ = std::move(clock); }
void SetHistory::set_pointer_probe(PointerProbe probe) { pointer_ = std::move(probe); }
void SetHistory::set_violation_handler(ViolationHandler handler) { on_violation_ = std::move(handler); }
void SetHistory::set_on_applied(std::function<void(const UndoScope&)> on_applied) { on_applied_ = std::move(on_applied); }

double SetHistory::now() const
{
    if (clock_) {
        return clock_();
    }
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

SetParts SetHistory::capture(const UndoScope& scope) const
{
    SetParts p;
    if (scope.transport) {
        p.transport = engine_.capture_transport();
    }
    if (scope.master) {
        p.master = engine_.capture_master();
    }
    if (scope.spectrum && overlay_ != nullptr) {
        p.spectrum = overlay_->to_set();
    }
    for (std::size_t t = 0; t < 32 && t < engine_.track_count(); ++t) { // issue #452
        if ((scope.channels >> t & 1u) != 0) {
            p.channels.push_back({t, engine_.capture_channel(t)});
        }
    }
    if (scope.modulators) {
        p.modulators = engine_.capture_modulators();
    }
    for (std::size_t t = 0; t < UndoScope::max_tracks && t < engine_.track_count(); ++t) { // issue #455
        if ((scope.tracks >> t & 1u) != 0) {
            p.tracks.emplace_back(t, engine_.capture_track(t));
        }
    }
    if (scope.clips) { // issue #459: whole here; a step keeps what it changed (end)
        p.clips = engine_.capture_clips();
    }
    if (scope.scenes) { // issue #460
        p.scenes = engine_.capture_scenes();
    }
    if (scope.chain) {
        p.chain = engine_.chain();
    }
    if (scope.row && row_ != nullptr) { // issue #458
        p.row = row_now(*row_);
    }
    return p;
}

bool SetHistory::apply(const UndoStep& step, bool undo)
{
    const SetParts& to = undo ? step.before : step.after;
    const SetParts& from = undo ? step.after : step.before;
    // The parts that go through a queue first: a full one stops the whole
    // step before anything changed (all or nothing).
    std::optional<engine::SetModulators> mods_want; // issue #460: again once the scenes are back
    if (to.modulators && from.modulators) {
        // Only what this step changed (a modulator, a SCENE's values, the
        // assignments); the rest stays as it is now. A MACRO's value is
        // played live, not a step (ADR 0477 item 6): it stays where the
        // knob is now, unless the step made or unmade the MACRO.
        engine::SetModulators want = engine_.capture_modulators();
        const engine::SetModulators& t = *to.modulators;
        const engine::SetModulators& f = *from.modulators;
        for (std::size_t m = 0; m < engine::modulator_count; ++m) {
            if (!(t.slots[m] == f.slots[m])) {
                const float knob = want.slots[m].values[static_cast<std::size_t>(engine::MacroSetting::value)];
                const bool keep_knob = want.slots[m].type == engine::ModType::macro &&
                                       t.slots[m].type == engine::ModType::macro &&
                                       f.slots[m].type == engine::ModType::macro;
                want.slots[m] = t.slots[m];
                if (keep_knob) {
                    want.slots[m].values[static_cast<std::size_t>(engine::MacroSetting::value)] = knob;
                }
            }
            if (t.scene_values[m] != f.scene_values[m]) {
                want.scene_values[m] = t.scene_values[m];
            }
        }
        if (t.assignments != f.assignments) {
            want.assignments = t.assignments;
        }
        if (t.old_master_range != f.old_master_range) {
            want.old_master_range = t.old_master_range;
        }
        if (!engine_.restore_modulator_bank(want)) {
            return false;
        }
        mods_want = std::move(want);
    }
    if (to.transport && from.transport) {
        // Only the fields this step changed: a tempo TAPped since stays.
        engine::SetTransport want = engine_.capture_transport();
        const engine::SetTransport& t = *to.transport;
        const engine::SetTransport& f = *from.transport;
        if (t.tempo_bpm != f.tempo_bpm) {
            want.tempo_bpm = t.tempo_bpm;
        }
        if (t.beats_per_bar != f.beats_per_bar) {
            want.beats_per_bar = t.beats_per_bar;
        }
        if (t.launch_quantize != f.launch_quantize) {
            want.launch_quantize = t.launch_quantize;
        }
        if (t.add_last_bars != f.add_last_bars) {
            want.add_last_bars = t.add_last_bars;
        }
        if (!engine_.restore_transport(want)) {
            return false;
        }
    }
    if (to.clips && from.clips) {
        // Issue #459: the clips this step changed, through the engine (all
        // or nothing; it waits while a REC pass holds one). A clip the step
        // made goes once nothing uses it (let_go); one it brings back stays.
        std::vector<engine::ClipId> later;
        if (!engine_.restore_clips(*from.clips, *to.clips, later)) {
            return false;
        }
        keep_clips(to);
        const std::uint64_t fence = engine_.command_fence();
        for (const engine::ClipId c : later) {
            if (std::ranges::find(letting_go_, c, &LettingGo::clip) == letting_go_.end()) {
                letting_go_.push_back({c, fence, false});
            }
        }
    }
    if (to.master) {
        (void)engine_.restore_master(*to.master);
    }
    // Issue #452: each channel's fields this step changed; no queue (never
    // fails), nothing that plays stops.
    for (const SetParts::Channel& c : to.channels) {
        const auto f = std::find_if(from.channels.begin(), from.channels.end(),
                                    [&](const SetParts::Channel& x) { return x.track == c.track; });
        if (f == from.channels.end() || f->channel == c.channel) {
            continue;
        }
        engine::SetChannel want = engine_.capture_channel(c.track);
        take_changed(want, c.channel, f->channel);
        (void)engine_.restore_track_channel(c.track, want);
    }
    if (to.spectrum && overlay_ != nullptr && !(overlay_->to_set() == *to.spectrum)) {
        overlay_->set(to.spectrum->overlay);
    }
    // Issue #455: each track's instrument, only the fields this step changed,
    // through the publish path (no queue: it can't be refused). Shaping, key
    // detection and stretching start over for a sound that changed, on their
    // threads; nothing playing stops.
    for (const auto& [t, want_to] : to.tracks) {
        const auto f = std::ranges::find(from.tracks, t, &std::pair<std::size_t, engine::SetTrack>::first);
        if (f == from.tracks.end()) {
            continue;
        }
        const engine::SetTrack now = engine_.capture_track(t);
        const engine::SetTrack want = changed_track(now, want_to, f->second);
        if (!(want == now)) {
            (void)engine_.restore_track(t, want);
        }
    }
    // Issue #460: the scenes the step changed (made, taken out, moved, their
    // contents), then the SONG CHAIN (its steps name them). No queue: never
    // refused; what plays changes in place, nothing stops or launches.
    if (to.scenes && from.scenes && !(*to.scenes == *from.scenes)) {
        (void)engine_.restore_scenes(wanted_scenes(engine_.capture_scenes(), *to.scenes, *from.scenes));
        if (mods_want) {
            // A SCENE modulator's values for a scene brought back: the bank
            // kept only the scenes it had (its slots are as wanted already,
            // so nothing goes through the queue now).
            (void)engine_.restore_modulator_bank(*mods_want);
        }
    }
    if (to.chain && from.chain && !(*to.chain == *from.chain)) {
        (void)engine_.restore_chain_contents(*to.chain);
    }
    // Issue #458: the TRACKS row, only what the step changed (a track put on
    // or taken off, the order, a name, a colour).
    if (to.row && from.row && row_ != nullptr && !(*to.row == *from.row)) {
        restore_row(*row_, *to.row, *from.row);
    }
    return true;
}

std::uint32_t SetHistory::take_changes()
{
    std::uint32_t c = engine_.take_set_changes();
    if (row_ != nullptr && row_->serial() != row_serial_) {
        row_serial_ = row_->serial();
        c |= set_change_row;
    }
    if (overlay_ != nullptr && overlay_->serial() != overlay_serial_) {
        overlay_serial_ = overlay_->serial();
        c |= set_change_spectrum;
    }
    return c;
}

void SetHistory::observe_outside()
{
    const std::uint32_t c = take_changes();
    if (c == 0) {
        return;
    }
    if (depth_ > 0) {
        txn_changes_ |= c;
        return;
    }
    ++outside_; // the set is no longer what any step left
    ++seq_;
    for (std::size_t i = 0; i < part_seq_.size(); ++i) {
        if ((c >> i & 1u) != 0) {
            part_seq_[i] = seq_;
        }
    }
    if (not_a_step_ > 0 || !armed_) {
        return;
    }
    if (const std::uint32_t bad = c & ~set_changes_not_yet_steps; bad != 0) {
        violation({bad, false, {}});
    }
}

void SetHistory::observe()
{
    if (depth_ == 0) {
        observe_outside();
    }
}

void SetHistory::drop_changes()
{
    (void)take_changes();
}

void SetHistory::violation(Violation v)
{
    ++violations_;
    last_violation_ = v;
    if (on_violation_) {
        on_violation_(v);
    }
}

// ---- transactions -------------------------------------------------------------

SetHistory::Transaction::Transaction(SetHistory& history, std::string label, UndoScope scope, std::uint64_t merge)
    : history_(history)
{
    history_.begin(std::move(label), scope, merge);
    depth_ = history_.depth_;
}

SetHistory::Transaction::~Transaction() { history_.end(); }

void SetHistory::Transaction::keep_alive(std::size_t bytes) noexcept { history_.txn_.bytes += bytes; }

void SetHistory::Transaction::relabel(std::string label)
{
    if (depth_ == 1) {
        history_.txn_.label = std::move(label);
    }
}

SetHistory::NotAStep::NotAStep(SetHistory& history) : history_(history)
{
    history_.observe(); // what came before is judged as before
    ++history_.not_a_step_;
}

SetHistory::NotAStep::~NotAStep()
{
    history_.observe(); // allowed: a move played live
    --history_.not_a_step_;
}

void SetHistory::begin(std::string label, UndoScope scope, std::uint64_t merge)
{
    if (depth_ > 0) {
        // Joins the transaction open: the parts new to its scope from now.
        UndoScope added;
        added.transport = scope.transport && !txn_.scope.transport;
        added.master = scope.master && !txn_.scope.master;
        added.spectrum = scope.spectrum && !txn_.scope.spectrum;
        added.channels = scope.channels & ~txn_.scope.channels;
        added.modulators = scope.modulators && !txn_.scope.modulators;
        added.tracks = scope.tracks & ~txn_.scope.tracks;
        added.clips = scope.clips && !txn_.scope.clips;
        added.scenes = scope.scenes && !txn_.scope.scenes; // issue #460
        added.chain = scope.chain && !txn_.scope.chain;
        added.row = scope.row && !txn_.scope.row; // issue #458
        fill(txn_.before, capture(added));
        txn_.scope |= scope;
        ++depth_;
        return;
    }
    observe_outside();
    pending_.reset(); // an edit instead of the undo waiting for room
    depth_ = 1;
    txn_ = UndoStep{};
    txn_.label = std::move(label);
    txn_.scope = scope;
    txn_.merge = merge;
    txn_.before = capture(scope);
    txn_changes_ = 0;
}

void SetHistory::end()
{
    assert(depth_ > 0 && "SetHistory::end without begin");
    if (depth_ == 0 || --depth_ > 0) {
        return;
    }
    if (txn_.scope.row && txn_.scope.spectrum && row_ != nullptr && overlay_ != nullptr && !overlay_->empty()) {
        // Issue #458: a track taken off the TRACKS row leaves MASTER's
        // spectrum overlay in the same step (its undo puts both back).
        const TrackList& list = *row_;
        (void)overlay_->retain([&list](std::size_t t) { return list.position_of(t).has_value(); });
    }
    txn_changes_ |= take_changes();
    UndoStep step = std::move(txn_);
    txn_ = UndoStep{};
    step.after = capture(step.scope);
    step.bytes += kept_audio(step.before, step.after); // issue #455: sounds replaced or removed
    const std::uint32_t in_scope = step.scope.changes();
    if (const std::uint32_t outside = txn_changes_ & ~in_scope; outside != 0) {
        // Parts the step doesn't hold changed too: the saved marker and the
        // routing count them as changes outside a step.
        ++outside_;
        ++seq_;
        for (std::size_t i = 0; i < part_seq_.size(); ++i) {
            if ((outside >> i & 1u) != 0) {
                part_seq_[i] = seq_;
            }
        }
        if (armed_ && (outside & ~set_changes_not_yet_steps) != 0) {
            violation({outside & ~set_changes_not_yet_steps, true, step.label});
        }
    }
    land(std::move(step));
}

void SetHistory::add_step(std::string label, UndoScope scope, SetParts before, SetParts after)
{
    if (depth_ > 0) {
        return;
    }
    observe_outside();
    pending_.reset(); // a landing instead of the undo waiting
    UndoStep step;
    step.label = std::move(label);
    step.scope = scope;
    step.before = std::move(before);
    step.after = std::move(after);
    step.bytes = kept_audio(step.before, step.after);
    land(std::move(step));
}

void SetHistory::keep_clips(const SetParts& parts)
{
    if (!parts.clips || letting_go_.empty()) {
        return;
    }
    for (const engine::ClipsPartClip& c : parts.clips->clips) {
        if (c.clip != nullptr) {
            std::erase_if(letting_go_, [&c](const LettingGo& g) { return g.clip == c.id; });
        }
    }
}

void SetHistory::land(UndoStep step)
{
    if (step.before.clips && step.after.clips) {
        // Issue #459: only the clips and slots this step changed.
        engine::keep_changes(*step.before.clips, *step.after.clips);
        keep_clips(step.after); // a clip letting go that is edited again stays
    }
    const bool changed = !(step.before == step.after);
    const double t = now();
    UndoStep* top = done_.empty() ? nullptr : &done_.back();
    const bool merges = step.merge != 0 && open_ && top != nullptr && top->merge == step.merge &&
                        top->scope == step.scope && (open_kept_ || open_held_ || t - open_ms_ <= merge_idle_ms);
    if (merges) {
        if (top->before.clips && top->after.clips && step.before.clips && step.after.clips) {
            // Issue #459: the clips this step changed fold into the open
            // step's (a drag that copied the clip and went on in the copy).
            engine::fold_changes(*top->before.clips, *top->after.clips, *step.before.clips, *step.after.clips);
            step.after.clips = top->after.clips;
        }
        if (changed || !(top->after == step.after)) {
            top->after = std::move(step.after);
            top->label = std::move(step.label);
            bytes_ -= top->bytes;
            top->bytes = std::max(top->bytes, step.bytes);
            bytes_ += top->bytes;
            own_seq_ = ++seq_;
        }
        if (top->before == top->after) {
            // Back where it started (a drag returned): no step at all.
            bytes_ -= top->bytes;
            done_.pop_back();
            open_ = false;
            return;
        }
        open_ms_ = t;
        open_held_ = pointer_ && pointer_();
        trim();
        return;
    }
    open_ = false; // any other transaction closes the open step
    if (!changed) {
        return; // nothing changed: no step
    }
    for (const UndoStep& s : undone_) {
        bytes_ -= s.bytes; // a new step: what was undone can't come back
    }
    undone_.clear();
    step.id = ++next_id_;
    const bool mergeable = step.merge != 0;
    bytes_ += step.bytes;
    done_.push_back(std::move(step));
    own_seq_ = ++seq_;
    open_ = mergeable;
    open_held_ = mergeable && pointer_ && pointer_();
    open_kept_ = false;
    open_ms_ = t;
    trim();
}

void SetHistory::keep_open(std::uint64_t merge) noexcept
{
    if (open_ && merge != 0 && !done_.empty() && done_.back().merge == merge) {
        open_kept_ = true;
    }
}

void SetHistory::let_go()
{
    // Issue #459: a clip an undo took back goes once nothing uses it. The
    // commands sent before (a launch of it) are taken first and looked at a
    // tick later, so a launch that landed shows; nothing that plays stops.
    bool removed = false;
    for (std::size_t i = letting_go_.size(); i-- > 0;) {
        LettingGo& g = letting_go_[i];
        if (!g.fenced) {
            g.fenced = engine_.commands_taken(g.fence);
            continue;
        }
        switch (engine_.let_go_clip(g.clip)) {
        case engine::Engine::ClipLetGo::gone:
            letting_go_.erase(letting_go_.begin() + static_cast<std::ptrdiff_t>(i));
            removed = true;
            break;
        case engine::Engine::ClipLetGo::cancelled: // its launch waiting, cancelled: once that is taken
            g.fence = engine_.command_fence();
            g.fenced = false;
            break;
        case engine::Engine::ClipLetGo::used:
            break;
        }
    }
    if (removed) {
        drop_changes(); // the undo's own
    }
}

void SetHistory::trim()
{
    // The oldest go first; the newest step stays, whatever it holds.
    while (done_.size() > max_steps || (bytes_ > max_bytes && done_.size() > 1)) {
        base_id_ = done_.front().id;
        bytes_ -= done_.front().bytes;
        done_.pop_front();
    }
}

// ---- gestures -----------------------------------------------------------------

void SetHistory::pointer_released() noexcept
{
    if (open_ && open_held_ && !open_kept_) {
        open_ = false;
    }
}

void SetHistory::tick()
{
    if (depth_ > 0) {
        return;
    }
    observe_outside();
    let_go();
    if (open_ && !open_kept_) {
        if (open_held_) {
            if (!pointer_ || !pointer_()) {
                open_ = false; // the pointer came up unseen
            }
        } else if (now() - open_ms_ > merge_idle_ms) {
            open_ = false; // the run went idle
        }
    }
    if (pending_) {
        const bool undo = *pending_;
        if ((undo ? done_.empty() : undone_.empty())) {
            pending_.reset();
        } else if (apply(undo ? done_.back() : undone_.back(), undo)) {
            pending_.reset();
            drop_changes();
            landed_ = Landed{undo ? done_.back().label : undone_.back().label, !undo};
            const UndoScope scope = undo ? done_.back().scope : undone_.back().scope;
            if (undo) {
                undone_.push_back(std::move(done_.back()));
                done_.pop_back();
            } else {
                done_.push_back(std::move(undone_.back()));
                undone_.pop_back();
            }
            own_seq_ = ++seq_;
            if (on_applied_) {
                on_applied_(scope);
            }
        }
    }
}

// ---- undo and redo --------------------------------------------------------------

SetHistory::Outcome SetHistory::run(bool undo)
{
    if (depth_ > 0) {
        return Outcome::nothing;
    }
    observe_outside();
    open_ = false;
    if (pending_) {
        if (*pending_ == undo) {
            return Outcome::waiting;
        }
        pending_.reset(); // the other way: the waiting one is dropped
        return Outcome::nothing;
    }
    if (undo ? done_.empty() : undone_.empty()) {
        return Outcome::nothing;
    }
    pending_ = undo;
    tick(); // applies it now, unless a queue is full
    return pending_ ? Outcome::waiting : Outcome::done;
}

SetHistory::Outcome SetHistory::undo() { return run(true); }
SetHistory::Outcome SetHistory::redo() { return run(false); }

std::string_view SetHistory::undo_label() const noexcept
{
    return done_.empty() ? std::string_view{} : std::string_view{done_.back().label};
}

std::string_view SetHistory::redo_label() const noexcept
{
    return undone_.empty() ? std::string_view{} : std::string_view{undone_.back().label};
}

bool SetHistory::owns_undo(std::uint32_t local_parts)
{
    observe();
    if (!can_undo()) {
        return false;
    }
    for (std::size_t i = 0; i < part_seq_.size(); ++i) {
        if ((local_parts >> i & 1u) != 0 && part_seq_[i] > own_seq_) {
            return false;
        }
    }
    return true;
}

bool SetHistory::owns_redo(std::uint32_t local_parts)
{
    observe();
    if (!can_redo()) {
        return false;
    }
    for (std::size_t i = 0; i < part_seq_.size(); ++i) {
        if ((local_parts >> i & 1u) != 0 && part_seq_[i] > own_seq_) {
            return false;
        }
    }
    return true;
}

std::optional<SetHistory::Landed> SetHistory::take_landed()
{
    auto l = std::move(landed_);
    landed_.reset();
    return l;
}

void SetHistory::opened(bool saved)
{
    (void)take_changes(); // the opened set's own
    depth_ = 0;
    not_a_step_ = 0;
    txn_ = UndoStep{};
    done_.clear();
    undone_.clear();
    bytes_ = 0;
    base_id_ = ++next_id_;
    outside_ = 0;
    saved_ = saved ? std::optional<Mark>(Mark{base_id_, 0}) : std::nullopt;
    open_ = false;
    pending_.reset();
    landed_.reset();
    letting_go_.clear(); // issue #459: the old set's
    seq_ = 0;
    own_seq_ = 0;
    part_seq_.fill(0);
    armed_ = true;
}

} // namespace pun::ui
