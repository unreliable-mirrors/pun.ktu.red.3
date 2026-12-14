// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/view_state.hpp>

#include <algorithm>
#include <cmath>

namespace pun::ui {

namespace {

void hold_peak(std::array<float, 2>& shown, float left, float right) noexcept
{
    shown[0] = std::max(shown[0], left);
    shown[1] = std::max(shown[1], right);
}

TrackView* track_of(ViewState& state, std::uint32_t track) noexcept
{
    return track < max_tracks ? &state.tracks[track] : nullptr;
}

// Issue #87: MASTER's last 8 bars move on with the grid's bar.
void roll_master_bars(MasterView& master, std::uint32_t bar) noexcept
{
    if (bar == master.history_bar) {
        return;
    }
    const std::uint32_t moved = bar > master.history_bar ? std::min<std::uint32_t>(bar - master.history_bar, 8) : 8;
    for (auto* bars : {&master.peak_bars, &master.comp_gr_bars, &master.limit_gr_bars}) {
        for (std::size_t i = 0; i < bars->size(); ++i) {
            (*bars)[i] = i + moved < bars->size() ? (*bars)[i + moved] : 0.0f;
        }
    }
    master.history_bar = bar;
}

std::uint32_t fold_meter(ViewState& state, const engine::MeterEvent& m) noexcept
{
    auto& master = state.master;
    if (m.is_main()) {
        roll_master_bars(master, state.transport.bar);
        if (m.is_compressor_gr()) {
            master.comp_gr_db = m.left;
            master.comp_gr_bars.back() = std::max(master.comp_gr_bars.back(), m.left);
            return dirty_master;
        }
        if (m.is_limiter_gr()) {
            master.limit_gr_db = m.left;
            master.limit_gr_bars.back() = std::max(master.limit_gr_bars.back(), m.left);
            return dirty_master;
        }
        if (m.is_clip()) {
            const bool was = master.clip;
            master.clip = true;
            return was ? dirty_none : dirty_master;
        }
        hold_peak(master.peak, m.left, m.right);
        master.peak_bars.back() = std::max({master.peak_bars.back(), m.left, m.right});
        if ((m.left > 1.0f || m.right > 1.0f) && !master.clip) {
            master.clip = true;
            return dirty_meters | dirty_master;
        }
        return dirty_meters;
    }
    if (m.is_cue()) {
        hold_peak(master.cue_peak, m.left, m.right);
        return dirty_meters;
    }
    auto* t = track_of(state, m.channel);
    if (t == nullptr) {
        return dirty_none;
    }
    if (m.is_compressor_gr()) {
        t->comp_gr_db = m.left;
        return dirty_meters;
    }
    if (m.is_fx_gr()) { // issue #257: a COMP slot's GR, for its head
        if (m.fx_gr_slot() < t->fx_gr_db.size()) {
            t->fx_gr_db[m.fx_gr_slot()] = m.left;
            t->fx_gr_now_db[m.fx_gr_slot()] = m.right; // issue #336: with a GATE's light
            t->fx_gate_open[m.fx_gr_slot()] = m.open;
            return dirty_meters;
        }
        return dirty_none;
    }
    if (m.slot == engine::MeterEvent::channel_output) {
        hold_peak(t->out_peak, m.left, m.right);
        // Issue #86: the bar's peak (the last 8 bars) and the CLIP latch.
        const std::uint32_t bar = state.transport.bar;
        if (bar != t->peak_bar) {
            const std::uint32_t moved = bar > t->peak_bar ? std::min<std::uint32_t>(bar - t->peak_bar, 8) : 8;
            for (std::size_t i = 0; i < t->bar_peaks.size(); ++i) {
                t->bar_peaks[i] = i + moved < t->bar_peaks.size() ? t->bar_peaks[i + moved] : 0.0f;
            }
            t->peak_bar = bar;
        }
        t->bar_peaks.back() = std::max({t->bar_peaks.back(), m.left, m.right});
        if ((m.left > 1.0f || m.right > 1.0f) && !t->clip_latched) {
            t->clip_latched = true;
            return dirty_meters | dirty_tracks;
        }
        return dirty_meters;
    }
    if (m.is_fx_slot() && m.slot < t->fx_peak.size()) {
        hold_peak(t->fx_peak[m.slot], m.left, m.right); // issue #86
        return dirty_meters;
    }
    return dirty_none;
}

// ADR 0323: a new meter landed on a bar line while the song plays. The
// song's anchor moves to that bar line: the one of the old meter nearest the
// song position (the block's playhead, at most a block before it).
void song_meter_lands(TransportView& t, std::uint32_t beats_per_bar) noexcept
{
    if (!t.playing || beats_per_bar == 0 || beats_per_bar == t.song_beats_per_bar) {
        return;
    }
    const auto old = static_cast<double>(std::max<std::uint32_t>(1, t.song_beats_per_bar));
    const double bars = std::max(0.0, std::round((t.song_beats - t.song_meter_beat) / old));
    t.song_meter_beat += bars * old;
    t.song_meter_bar += static_cast<std::uint32_t>(bars);
    t.song_beats_per_bar = beats_per_bar;
}

} // namespace

std::uint32_t fold_event(ViewState& state, const engine::Event& e) noexcept
{
    ++state.events;
    switch (e.type) {
    case engine::EventType::cpu_load: {
        const float load = e.payload.cpu_load.load;
        state.cpu.last = load;
        state.cpu.window_worst = std::max(state.cpu.window_worst, load);
        state.cpu.window_sum += static_cast<double>(load);
        ++state.cpu.window_count;
        if (load >= 1.0f) {
            ++state.cpu.overruns; // issue #79: the callback missed its deadline
            return dirty_cpu;
        }
        return dirty_none; // shown once a second (ViewModel rolls the window)
    }
    case engine::EventType::voice_count:
        if (state.cpu.voices == e.payload.voice_count.active_voices) {
            return dirty_none;
        }
        state.cpu.voices = e.payload.voice_count.active_voices;
        return dirty_cpu;
    case engine::EventType::playhead:
        state.transport.song_beats = e.payload.playhead.beat_position;
        state.engine_time = e.sample_time; // issue #98: REC's elapsed time
        return dirty_none; // the TOP BAR reads the song position each frame (0125)
    case engine::EventType::midi_fx_step: { // issue #84: the arp's step strip
        const auto& s = e.payload.midi_fx_step;
        if (s.track >= max_tracks || s.slot >= 4) {
            return dirty_none;
        }
        auto& v = state.tracks[s.track].fx_steps[s.slot];
        if (!s.playing) {
            v.playing = false;
            return dirty_midi_fx;
        }
        if (s.steps != v.steps) {
            v.pattern.fill(0); // a new pattern
        }
        v.step = s.step;
        v.steps = s.steps;
        v.pitch = s.pitch;
        v.playing = true;
        v.pattern[s.step % MidiFxStepView::pattern_capacity] = static_cast<std::uint8_t>(s.pitch + 1);
        state.notes.push({s.track, s.pitch, s.velocity, true}); // issue #89: the track words
        return dirty_midi_fx;
    }
    case engine::EventType::transport: {
        const auto& t = e.payload.transport;
        if (t.playing && !state.transport.playing) {
            // PLAY starts the song at its bar line (0061); the block's
            // playhead event came before the start, holding the old position.
            // Its meter counts from there (ADR 0323).
            state.transport.song_beats = 0.0;
            state.transport.song_meter_beat = 0.0;
            state.transport.song_meter_bar = 0;
            state.transport.song_beats_per_bar = std::max<std::uint32_t>(1, t.beats_per_bar);
        }
        state.transport.playing = t.playing;
        state.transport.armed = t.armed;
        state.transport.tempo_bpm = t.tempo_bpm;
        state.transport.beats_per_bar = t.beats_per_bar;
        song_meter_lands(state.transport, t.beats_per_bar);
        return dirty_transport;
    }
    case engine::EventType::beat: {
        const auto& b = e.payload.beat;
        if (b.beat == 0) {
            song_meter_lands(state.transport, b.beats_per_bar); // its bar line's event comes first
        }
        if (b.beat == 0) { // issue #357
            auto& lines = state.transport.bar_lines;
            lines[b.bar % lines.size()] = {b.bar, std::max<std::uint32_t>(1, b.beats_per_bar), e.sample_time};
        }
        state.transport.bar = b.bar;
        state.transport.beat = b.beat;
        state.transport.beats_per_bar = b.beats_per_bar;
        state.transport.grid_tempo_bpm = b.tempo_bpm;
        return dirty_transport;
    }
    case engine::EventType::input_level:
        return dirty_none; // the inputs' own meters come with SOUND IN
    case engine::EventType::track_level: {
        auto* t = track_of(state, e.payload.track_level.track);
        if (t == nullptr) {
            return dirty_none;
        }
        hold_peak(t->source_peak, e.payload.track_level.left, e.payload.track_level.right);
        return dirty_meters;
    }
    case engine::EventType::meter:
        return fold_meter(state, e.payload.meter);
    case engine::EventType::key: {
        const auto& k = e.payload.key;
        auto* t = track_of(state, k.track);
        if (t == nullptr || k.sound != 0) {
            return dirty_none;
        }
        t->root_note = k.root_note;
        t->root_origin = k.origin;
        t->key_analyzing = k.analyzing;
        t->key_detected = k.detected;
        t->root_cents = k.root_cents;
        ++t->key_events;
        return dirty_tracks;
    }
    case engine::EventType::voice_position: {
        // Issue #82: folded per round; shown when its last event is in.
        const auto& v = e.payload.voice_position;
        auto& p = state.playheads;
        if (v.count == 0) {
            p.next_count = 0;
            const bool had = p.count > 0;
            p.count = 0;
            ++p.rounds;
            return had ? dirty_playheads : dirty_none;
        }
        if (v.index == 0) {
            p.next_count = 0;
        }
        if (v.index == p.next_count && p.next_count < p.next.size()) {
            Playhead& h = p.next[p.next_count++];
            h.position = v.position;
            h.slot = v.slot();
            // Issue #201: a keymap layer's tape field names its zone.
            h.keymap_zone = static_cast<std::int16_t>(v.keymap_zone());
            h.tape_left_ms = h.keymap_zone >= 0 ? engine::VoicePositionEvent::no_tape : v.tape_left_ms;
            h.track = v.track();
            h.note = v.note;
            h.b = v.is_b();
            h.reverse = v.reverse;
        } else {
            p.next_count = p.next.size() + 1; // an event missed: this round is not shown
        }
        if (static_cast<std::size_t>(v.index) + 1 == v.count && p.next_count == v.count) {
            std::copy_n(p.next.begin(), p.next_count, p.shown.begin());
            p.count = p.next_count;
            p.next_count = 0;
            ++p.rounds;
            return dirty_playheads;
        }
        return dirty_none;
    }
    case engine::EventType::root_set:
    case engine::EventType::key_not_cached:
        return dirty_none; // for the blocks that show them
    case engine::EventType::take_armed: {
        const auto& a = e.payload.take_armed;
        auto* t = track_of(state, a.track);
        if (t == nullptr) {
            return dirty_none;
        }
        t->take_armed = a.armed;
        t->take_beats_left = a.beats_left;
        t->take_bars = a.bars;
        if (a.armed) {
            t->take_lost = false; // a new take clears the last one's error
        }
        return dirty_tracks;
    }
    case engine::EventType::take_rec: { // issue #98
        const auto& r = e.payload.take_rec;
        auto* t = track_of(state, r.track);
        if (t == nullptr) {
            return dirty_none;
        }
        t->take_recording = r.recording;
        t->take_rec_into = r.into;
        if (r.recording) {
            t->take_rec_start = e.sample_time;
            t->take_rec_capped = false;
            t->take_lost = false; // a new take clears the last one's error
        } else {
            t->take_rec_capped = r.capped;
            if (r.capped) {
                ++t->takes_capped;
            }
        }
        return dirty_tracks;
    }
    case engine::EventType::take: {
        const auto& r = e.payload.take;
        auto* t = track_of(state, r.track);
        if (t == nullptr) {
            return dirty_none;
        }
        if (r.bars > 0) {
            t->take_armed = false; // a KEEP's result (a REC take's, bars 0, leaves a KEEP armed as it is)
        }
        t->take_lost = r.result == engine::TakeResult::lost;
        if (r.result == engine::TakeResult::kept) {
            ++t->takes_kept;
            t->last_take_over_sound = t->has_sound; // issue #102: SHAPE stays
            t->last_take_channels = r.channels;     // issue #295: a silent side
            t->has_sound = true;
            if (r.sound == 0) {
                t->key_events_at_take = t->key_events; // its ANALYZING... ends at a later key event
                t->last_take_bars = r.bars;
                t->last_take_frames = r.frames;
            }
        } else if (r.result == engine::TakeResult::nothing_to_keep) {
            ++t->takes_nothing;
        }
        return dirty_tracks;
    }
    case engine::EventType::clip_note: {
        // `sounding` comes with clip_step; the pitches (issue #85) with each note.
        const auto& n = e.payload.clip_note;
        auto* t = track_of(state, n.track);
        if (t == nullptr || n.pitch > 127) {
            return dirty_none;
        }
        const std::uint64_t bit = std::uint64_t{1} << (n.pitch % 64);
        if (n.on) {
            t->clip_pitches[n.pitch / 64] |= bit;
            state.notes.push({n.track, n.pitch, n.velocity, false}); // issue #89: the track words
        } else {
            t->clip_pitches[n.pitch / 64] &= ~bit;
        }
        return dirty_clip_bar;
    }
    case engine::EventType::clip_step: {
        const auto& s = e.payload.clip_step;
        auto* t = track_of(state, s.track);
        if (t == nullptr) {
            return dirty_none;
        }
        t->clip_playing = s.playing;
        t->step = s.playing ? s.step : 0;
        t->steps = s.steps;
        t->sounding = s.sounding;
        if (s.playing) {
            t->clip = s.clip;
        } else {
            t->clip_pitches = {}; // stopped: every note is off (0063)
        }
        return dirty_tracks | dirty_clip_bar;
    }
    case engine::EventType::clip_launch: {
        const auto& l = e.payload.clip_launch;
        auto* t = track_of(state, l.track);
        if (t == nullptr) {
            return dirty_none;
        }
        switch (l.kind) {
        case engine::ClipLaunchKind::pending:
            t->launch_pending = true;
            t->stop_pending = l.clip == 0;
            t->pending_clip = l.clip;
            break;
        case engine::ClipLaunchKind::started:
            t->clip = l.clip;
            t->launch_pending = false;
            t->stop_pending = false;
            break;
        case engine::ClipLaunchKind::stopped:
            if (t->stop_pending) {
                t->launch_pending = false;
                t->stop_pending = false;
            }
            if (t->clip == l.clip) {
                t->clip = 0;
                t->clip_playing = false;
            }
            break;
        case engine::ClipLaunchKind::cancelled:
            t->launch_pending = false;
            t->stop_pending = false;
            break;
        }
        return dirty_tracks;
    }
    case engine::EventType::rec_armed: {
        const auto& r = e.payload.rec;
        auto* t = track_of(state, r.track);
        if (t == nullptr) {
            return dirty_none;
        }
        t->rec_armed = r.armed;
        t->rec_stopping = r.armed && r.stopping;
        t->rec_beats_left = r.beats_left;
        return dirty_tracks;
    }
    case engine::EventType::rec_started:
    case engine::EventType::rec_stopped: {
        auto* t = track_of(state, e.payload.rec.track);
        if (t == nullptr) {
            return dirty_none;
        }
        t->recording = e.type == engine::EventType::rec_started;
        return dirty_tracks;
    }
    case engine::EventType::scene_launch: {
        const auto& l = e.payload.scene_launch;
        auto& s = state.scene;
        switch (l.kind) {
        case engine::ClipLaunchKind::pending:
            s.launch_pending = true;
            s.stop_all_pending = l.scene == 0;
            s.pending = l.scene;
            s.pending_source = l.source;
            s.pending_quantize = l.quantize;
            break;
        case engine::ClipLaunchKind::started:
            s.playing = l.scene;
            s.source = l.source;
            s.bar = 0;
            if (s.pending == l.scene) {
                s.launch_pending = false;
                s.pending = 0;
            }
            break;
        case engine::ClipLaunchKind::stopped:
            if (s.playing == l.scene) {
                s.playing = 0;
            }
            if (s.stop_all_pending) {
                s.launch_pending = false;
                s.stop_all_pending = false;
            }
            break;
        case engine::ClipLaunchKind::cancelled:
            if (s.pending == l.scene) {
                s.launch_pending = false;
                s.stop_all_pending = false;
                s.pending = 0;
            }
            break;
        }
        return dirty_scenes;
    }
    case engine::EventType::scene_position: {
        const auto& p = e.payload.scene_position;
        auto& s = state.scene;
        s.playing = p.scene;
        s.bar = p.bar;
        s.bars = p.bars;
        return dirty_scenes;
    }
    case engine::EventType::chain_position: // issue #146: the SONG CHAIN's position, as posted
        state.chain = e.payload.chain_position;
        return dirty_chain;
    }
    return dirty_none;
}

std::uint32_t decay_meters(ViewState& state, double seconds) noexcept
{
    const float factor = static_cast<float>(std::pow(10.0, -meter_fall_db_per_second * seconds / 20.0));
    constexpr float floor = 1.0e-4f; // -80 dB: gone
    bool showing = false; // something moved (falling, or the last step to 0)
    const auto fall = [&](std::array<float, 2>& level) {
        for (float& v : level) {
            if (v == 0.0f) {
                continue;
            }
            showing = true;
            v = v * factor < floor ? 0.0f : v * factor;
        }
    };
    for (auto& t : state.tracks) {
        fall(t.out_peak);
        fall(t.source_peak);
        for (auto& p : t.fx_peak) {
            fall(p);
        }
    }
    fall(state.master.peak);
    fall(state.master.cue_peak);
    return showing ? dirty_meters : dirty_none;
}

} // namespace pun::ui
