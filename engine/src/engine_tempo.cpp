// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A tempo per scene (issue #339, ADR 0370; engine.hpp). Audio thread: where a
// scene lands, its TEMPO goes to the clock (Clock::ramp_tempo). Off it: every
// KEEP PITCH sound is stretched ahead for the tempos the scenes ask for, and
// the keys their clips play are pitched from each copy, so a launch finds
// them ready (TempoCopies, project_snapshot.hpp).

#include <pun/engine/engine.hpp>

#include <algorithm>
#include <bitset>
#include <utility>

namespace pun::engine {

// ---- audio thread -----------------------------------------------------------

void Engine::land_scene_tempo(const Scene& scene, bool resumed, std::uint32_t pos, std::int64_t now) noexcept
{
    const SceneContents& c = scene.contents();
    if (!c.has_tempo() || (resumed && tempo_by_hand_)) {
        return; // after STOP and PLAY a tempo set by hand since stays
    }
    const GridState g = clock_->grid();
    const bool at_beat = g.frames_to_next_beat == 0;
    const std::uint32_t bar = at_beat ? g.next_boundary_beats_per_bar() : g.beats_per_bar;
    const double before = clock_->state().tempo_bpm;
    if (!clock_->ramp_tempo(c.tempo_bpm, static_cast<double>(c.ramp_bars) * static_cast<double>(bar))) {
        return; // it follows an outside source
    }
    tempo_by_hand_ = false;
    scene_tempo_bpm_.store(c.tempo_bpm, std::memory_order_release);
    const double after = clock_->state().tempo_bpm;
    scene_ramp_to_ = c.ramp_bars > 0 && after != c.tempo_bpm ? c.tempo_bpm : 0.0;
    if (after != before) {
        post_transport(now);
    }
    tempo_moved(pos, !at_beat);
}

void Engine::tempo_moved(std::uint32_t pos, bool inside_beat) noexcept
{
    const GridState g = clock_->grid();
    mod_.set_time(pos, g);
    if (inside_beat) { // the beat in progress has another length from here
        add_fx_beats(pos, g.beat_position, 0);
        for (const auto& m : midi_fx_) {
            m->retime();
        }
    }
}

void Engine::hold_tempo_ramp(std::int64_t now) noexcept
{
    if (scene_ramp_to_ <= 0.0) {
        return;
    }
    scene_ramp_to_ = 0.0;
    const double bpm = clock_->state().tempo_bpm;
    if (clock_->set_tempo(bpm)) {
        scene_tempo_bpm_.store(bpm, std::memory_order_release);
        post_transport(now);
    }
}

void Engine::take_start_ramp() noexcept
{
    if (start_ramp_beats_ > 0.0) {
        if (clock_->ramp_tempo(start_ramp_bpm_, start_ramp_beats_)) {
            scene_ramp_to_ = start_ramp_bpm_;
        }
        start_ramp_beats_ = 0.0;
    }
}

void Engine::take_note_tempo(VoicePool& pool, const SamplerZone& zone) const noexcept
{
    if (zone.tempo_copies != nullptr || zone.b.tempo_copies != nullptr) {
        const GridState g = clock_->grid();
        pool.set_song_tempo(g.frames_to_next_beat == 0 ? g.next_tempo_bpm : g.tempo_bpm);
    }
}

// ---- control thread ---------------------------------------------------------

double Engine::song_tempo_bpm() const noexcept
{
    // A tempo asked for that the audio thread hasn't taken yet wins.
    const bool waiting = tempos_sent_.load(std::memory_order_acquire) != tempos_taken_.load(std::memory_order_acquire);
    const double scene = scene_tempo_bpm_.load(std::memory_order_acquire);
    return scene > 0.0 && !waiting ? scene : set_tempo_bpm_.load(std::memory_order_relaxed);
}

void Engine::set_start_ramp(double bpm, double beats) noexcept
{
    start_ramp_bpm_ = bpm;
    start_ramp_beats_ = beats;
}

void Engine::add_to_timeline(SongTimeline& timeline, std::span<const ChainStep> steps) const
{
    const std::uint32_t meter = set_meter();
    for (const ChainStep& step : steps) {
        const std::shared_ptr<const Scene> scene = scene_store_.get(step.scene);
        if (scene == nullptr) {
            continue;
        }
        const SceneContents& c = scene->contents();
        if (c.has_tempo()) {
            timeline.tempo(c.tempo_bpm, static_cast<double>(c.ramp_bars) * static_cast<double>(meter));
        }
        const std::uint64_t bars = step.scene_length() ? bars_holding(scene_length_beats(step.scene), meter) : step.length;
        timeline.add_beats(bars * step.repeat * meter);
    }
}

SongTimeline Engine::timeline_after(std::span<const ChainStep> before, double rate) const
{
    SongTimeline t(set_tempo_bpm(), rate);
    add_to_timeline(t, before);
    const auto at = static_cast<double>(t.beats());
    const TempoMap& m = t.map_at(at);
    SongTimeline from(m.tempo_at(at), rate);
    if (!m.steady_at(at)) {
        from.tempo(m.to, m.beat + m.beats - at); // the rest of its ramp
    }
    return from;
}

SongTimeline Engine::chain_timeline() const
{
    SongTimeline t(set_tempo_bpm());
    add_to_timeline(t, chain_store_.contents().steps);
    return t;
}

// ---- KEEP PITCH ahead for the scenes' tempos --------------------------------

void Engine::plan_scene_tempos()
{
    std::vector<double> tempos;
    std::vector<std::bitset<128>> keys;
    for (const SceneId id : scene_store_.order()) {
        const double bpm = scene_store_.get(id)->contents().tempo_bpm;
        if (bpm > 0.0 && tempos.size() < tempo_copies_max_ &&
            std::find(tempos.begin(), tempos.end(), bpm) == tempos.end()) {
            tempos.push_back(bpm);
        }
    }
    if (!tempos.empty()) { // the keys every scene's clips play: one without a TEMPO plays at any of them
        keys.resize(track_count_);
        for (const SceneId id : scene_store_.order()) {
            const std::shared_ptr<const Scene> s = scene_store_.get(id);
            for (std::size_t t = 0; t < s->contents().slots.size() && t < track_count_; ++t) {
                const ClipId slot = s->contents().slots[t];
                const std::shared_ptr<const Clip> c = slot != no_clip ? clip_store_.get(slot) : nullptr;
                if (c != nullptr) {
                    for (const ClipNote& n : c->notes()) {
                        keys[t].set(n.pitch & 127u);
                    }
                }
            }
        }
    }
    std::lock_guard lock(shape_mutex_);
    if (tempos == copy_tempos_ && keys == copy_keys_) {
        return;
    }
    copy_tempos_ = std::move(tempos);
    copy_keys_ = std::move(keys);
    for (const auto& in : instruments_) {
        bool changed = false;
        for (const SoundSlot sound : {SoundSlot::a, SoundSlot::b}) {
            changed = (in->given_set && plan_tempo_copies_locked(*in, sound)) || changed;
        }
        if (changed) {
            (void)publish_current_locked(*in);
        }
    }
}

bool Engine::plan_tempo_copies_locked(Instrument& in, SoundSlot sound)
{
    SoundState& s = in.sounds[index(sound)];
    const std::shared_ptr<const Sample>& source = given_source(in, sound);
    const SamplerZone& zone = in.given.zone;
    const SoundShape& shape = sound == SoundSlot::b ? zone.b.shape : zone.shape;
    const bool slicing = sound == SoundSlot::b ? zone.b.slices.slicing() : zone.slices.slicing();
    std::vector<TempoCopyState> next;
    std::size_t bytes = 0;
    if (!copy_tempos_.empty() && source != nullptr && shape.mode == TimeMode::bars && shape.keep_pitch) {
        std::size_t left = tempo_copy_bytes_;
        for (const auto& other : instruments_) {
            for (const SoundState& o : other->sounds) {
                left -= &o == &s ? 0 : std::min(left, o.copy_bytes);
            }
        }
        std::vector<std::uint8_t> keys; // a slice plays at the sound's own pitch
        const int offset = sound == SoundSlot::b ? std::clamp(zone.b_offset_semitones, -SamplerZone::max_b_offset,
                                                              SamplerZone::max_b_offset)
                                                 : 0;
        for (int n = 0; n < 128 && !slicing && in.track < copy_keys_.size(); ++n) {
            if (copy_keys_[in.track].test(static_cast<std::size_t>(n)) && n + offset >= 0 && n + offset < 128) {
                keys.push_back(static_cast<std::uint8_t>(n + offset));
            }
        }
        // The set's own tempo first: where the song starts, and goes back to.
        std::vector<double> tempos{set_tempo_bpm_.load(std::memory_order_relaxed)};
        tempos.insert(tempos.end(), copy_tempos_.begin(), copy_tempos_.end());
        for (const double bpm : tempos) {
            SoundShape at = shape;
            at.tempo_bpm = bpm;
            TempoCopyState c;
            c.source = source;
            c.shape = read_shape(*source, at);
            const auto same = [&c](const TempoCopyState& o) {
                return o.source == c.source && o.shape.same_render(c.shape);
            };
            if (std::any_of(next.begin(), next.end(), same)) {
                continue;
            }
            const std::size_t one = static_cast<std::size_t>(std::max<std::int64_t>(c.shape.frames, 0)) *
                                    source->channel_count() * sizeof(float);
            if (one > left - std::min(left, bytes)) {
                continue; // no room: plays the nearest
            }
            bytes += one;
            if (one * keys.size() <= left - std::min(left, bytes)) {
                c.asked = keys;
                bytes += one * keys.size();
            }
            if (const auto was = std::find_if(s.copies.begin(), s.copies.end(), same); was != s.copies.end()) {
                c.sample = was->sample;
                c.keys = was->keys;
                c.failed = was->failed;
            } else if (c.shape.as_is) {
                c.sample = source;
            } else if (s.stretched != nullptr && s.stretched_source == source && s.stretched_shape.same_render(c.shape)) {
                c.sample = s.stretched;
            }
            next.push_back(std::move(c));
        }
    }
    const bool changed = next.size() != s.copies.size() ||
                         !std::equal(next.begin(), next.end(), s.copies.begin(),
                                     [](const TempoCopyState& a, const TempoCopyState& b) {
                                         return a.source == b.source && a.shape.same_render(b.shape) &&
                                                a.sample == b.sample && a.asked == b.asked;
                                     });
    s.copies = std::move(next);
    s.copy_bytes = bytes;
    if (changed) {
        copy_plan_.fetch_add(1, std::memory_order_acq_rel); // a render for the old plan stops
        stretch_workers_->wake();
    }
    return changed;
}

std::shared_ptr<const TempoCopies> Engine::tempo_copies_locked(Instrument& in, SoundSlot sound)
{
    SoundState& s = in.sounds[index(sound)];
    if (s.copies.empty()) {
        return nullptr;
    }
    auto out = std::make_shared<TempoCopies>();
    for (TempoCopyState& c : s.copies) {
        if (c.sample == nullptr && s.stretched != nullptr && s.stretched_source == c.source &&
            s.stretched_shape.same_render(c.shape)) {
            c.sample = s.stretched; // the sound itself got there first
        }
        if (c.sample == nullptr) {
            continue;
        }
        TempoCopy copy;
        copy.sample = c.sample;
        copy.shape = c.shape;
        const Root root = root_at_locked(in, sound, c.shape.semitones);
        copy.root_key = root.note;
        copy.fine_tune_cents = root.cents == 0.0 ? 0.0 : -root.cents;
        if (!c.asked.empty()) {
            if (c.keys == nullptr) {
                PitchCacheSettings settings = in.caches[index(sound)]->settings();
                settings.background = false; // render_tempo_copy_next()
                settings.range_semitones = 0;
                c.keys = std::make_shared<PitchCache>(settings);
            }
            c.keys->set_sound(copy.sample, copy.root_key, copy.fine_tune_cents); // the same again: nothing
            c.keys->request_keys(c.asked);
            for (const std::uint8_t note : c.asked) {
                if (std::shared_ptr<const Sample> key = c.keys->copy(note); key != nullptr) {
                    copy.keys.emplace_back(note, std::move(key));
                }
            }
        }
        out->push_back(std::move(copy));
    }
    return out->empty() ? nullptr : out;
}

bool Engine::render_tempo_copy_next()
{
    Instrument* in = nullptr;
    SoundSlot sound = SoundSlot::a;
    std::shared_ptr<const Sample> source;
    ShapeReadout shape;
    std::shared_ptr<PitchCache> keys;
    std::uint64_t plan = 0;
    for (const auto& i : instruments_) { // the sounds playing now first
        for (const auto& st : i->stretchers) {
            if (st->stats().pending) {
                return false;
            }
        }
    }
    {
        std::lock_guard lock(shape_mutex_);
        if (closing_.load()) {
            return false;
        }
        plan = copy_plan_.load(std::memory_order_acquire);
        for (const bool want_sample : {true, false}) { // every sound's copies, then their keys
            for (std::size_t i = 0; i < instruments_.size() && in == nullptr; ++i) {
                for (const SoundSlot slot : {SoundSlot::a, SoundSlot::b}) {
                    const SoundState& s = instruments_[i]->sounds[index(slot)];
                    const auto c = std::find_if(s.copies.begin(), s.copies.end(), [&](const TempoCopyState& x) {
                        return want_sample ? x.sample == nullptr && !x.failed
                                           : x.keys != nullptr && x.keys->pending_keys() > 0;
                    });
                    if (c != s.copies.end()) {
                        in = instruments_[i].get();
                        sound = slot;
                        source = c->source;
                        shape = c->shape;
                        keys = want_sample ? nullptr : c->keys;
                        break;
                    }
                }
            }
        }
    }
    if (in == nullptr) {
        return false;
    }
    if (keys != nullptr) {
        const bool did = keys->render_next();
        (void)keys->collect();
        if (keys->pending_keys() == 0) {
            std::lock_guard lock(shape_mutex_);
            if (!closing_.load()) {
                (void)publish_current_locked(*in);
            }
            return true;
        }
        return did;
    }
    const auto stale = [this, plan] {
        return closing_.load(std::memory_order_relaxed) || copy_plan_.load(std::memory_order_relaxed) != plan;
    };
    std::shared_ptr<const Sample> made;
    try {
        made = shape.stretch ? render_stretched_shape(*source, shape, stretch_settings_, stale)
                             : render_shape(*source, shape, pool_.sinc_table());
    } catch (...) {
        made = nullptr; // e.g. out of memory: the nearest copy plays
    }
    const bool stopped = made == nullptr && stale();
    std::lock_guard lock(shape_mutex_);
    if (closing_.load()) {
        return false;
    }
    SoundState& s = in->sounds[index(sound)];
    bool landed = false;
    for (TempoCopyState& c : s.copies) {
        if (c.source == source && c.shape.same_render(shape) && c.sample == nullptr) {
            c.sample = made;
            c.failed = made == nullptr && !stopped;
            landed = landed || made != nullptr;
        }
    }
    if (landed) {
        (void)publish_current_locked(*in);
    }
    return true;
}

bool Engine::tempo_copies_ready() const
{
    std::lock_guard lock(shape_mutex_);
    for (const auto& in : instruments_) {
        for (const SoundState& s : in->sounds) {
            for (const TempoCopyState& c : s.copies) {
                if ((c.sample == nullptr && !c.failed) || (c.keys != nullptr && c.keys->pending_keys() > 0)) {
                    return false;
                }
            }
        }
    }
    return true;
}

} // namespace pun::engine
