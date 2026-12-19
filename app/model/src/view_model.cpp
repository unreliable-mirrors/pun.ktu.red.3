// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/view_model.hpp>

#include <pun/engine/engine.hpp>
#include <pun/ui/demo_device.hpp>
#include <pun/ui/modulators.hpp> // the modulators' undo labels (issue #454)
#include <pun/ui/shape_controls.hpp> // with_osc (issue #169)
#include <pun/ui/midi_fx_row.hpp>   // midi_fx_name (issue #453)
#include <pun/ui/mod_targets.hpp>    // undo labels (issue #452)
#include <pun/ui/track_fx.hpp>       // track_fx_name (issue #452)

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <string_view>

namespace pun::ui {

namespace {
constexpr double cpu_window_ms = 1000.0; // 0070: the worst of the last second
constexpr double device_warm_ms = 1000.0; // issue #319: no dropouts counted in a device's first second
constexpr double sound_poll_ms = 250.0;  // the selected track's sound, between take events
} // namespace

ViewModel::ViewModel(engine::Engine& engine, CommandSink send)
    : engine_(engine), send_(std::move(send)), spectrum_source_(engine), spectrum_switch_(spectrum_source_),
      spectrum_(spectrum_switch_), history_(engine)
{
    history_.set_on_applied([this](const UndoScope& scope) { applied(scope); });
    engine_.set_root_by_caller(true); // issue #455: SET ROOT's note lands in update(), as a step
    engine_.set_takes_by_caller(true); // issue #456: so do REC and KEEP's takes
}

// Issue #451: an undo or redo put a step's parts back; what shows them
// follows at once.
void ViewModel::applied(const UndoScope& scope)
{
    if (scope.transport) {
        const engine::SetTransport t = engine_.capture_transport();
        auto& tr = state_.transport;
        if (t.tempo_bpm != tr.own_tempo_bpm) { // a tempo by hand, as set_tempo shows it
            tr.tempo_bpm = t.tempo_bpm;
            tr.song_tempo_bpm = t.tempo_bpm;
            tr.own_tempo_bpm = t.tempo_bpm;
        }
        tr.set_beats_per_bar = t.beats_per_bar;
        tr.launch_quantize = t.launch_quantize;
        pending_dirty_ |= dirty_transport | dirty_clip_bar;
    }
    if (scope.master) {
        master_changed();
    }
    if (scope.spectrum) {
        pending_dirty_ |= dirty_master_tab;
    }
    // Issue #455: a track's instrument; SHAPE follows its serial (polled).
    for (std::size_t t = 0; t < max_tracks && t < engine_.track_count(); ++t) {
        if ((scope.tracks >> t & 1u) != 0) {
            show_track_sound(t, engine_.track_zone(t).value_or(engine::SamplerZone{}));
        }
    }
    if (scope.tracks != 0) {
        pending_dirty_ |= dirty_tracks | dirty_shape | poll_keys();
    }
    if (scope.channels != 0) { // issue #452
        for (std::size_t t = 0; t < max_tracks; ++t) {
            if ((scope.channels >> t & 1u) != 0) {
                track_fx_changed(t);
                midi_fx_changed(t);
            }
        }
        pending_dirty_ |= dirty_tracks;
    }
    if (scope.modulators) {
        pending_dirty_ |= poll_bank() | dirty_modulators;
    }
    if (scope.clips) {
        // Issue #459: the CLIP BAR follows the track's clip (an undone copy:
        // the original), SCENES their slots, MIDI FX a print's effects.
        refresh_scenes();
        refresh_scene_clips();
        midi_fx_changed(state_.selected);
        pending_dirty_ |= dirty_clip_bar | dirty_scenes;
        (void)poll_clip_bar(last_ms_ < 0.0 ? 0.0 : last_ms_, true);
    }
    if (scope.scenes || scope.chain) { // issue #460
        reread_scenes();
    }
    if (scope.row) { // issue #458: the row follows its serial; the views redraw
        pending_dirty_ |= dirty_tracks | dirty_scenes;
    }
}

void ViewModel::use_demo_spectrum()
{
    if (spectrum_demo_ != nullptr) {
        return;
    }
    spectrum_.clear(); // the engine's taps go through the engine
    spectrum_demo_ = std::make_unique<DemoAnalysisTaps>();
    spectrum_switch_.use(spectrum_demo_.get());
}

void ViewModel::use_demo_device()
{
    demo_device_ = true;
    auto& cpu = state_.cpu;
    // A minute already played: the history full, oldest first.
    for (std::size_t s = CpuMonitor::history_seconds; s > 0; --s) {
        const double at = -static_cast<double>(s);
        const float worst = std::max(demo_device::load(at), demo_device::load(at + 0.5));
        cpu.monitor.second(worst, demo_device::load(at + 0.25));
        cpu.worst = worst;
    }
    cpu.last = demo_device::load(0.0);
    pending_dirty_ |= dirty_cpu;
}

std::uint32_t ViewModel::update(double now_ms)
{
    std::uint32_t dirty = dirty_none;

    // Meters fall first, so a peak that arrives in this frame shows in full.
    if (last_ms_ >= 0.0) {
        dirty |= decay_meters(state_, std::max(0.0, now_ms - last_ms_) / 1000.0);
    }
    last_ms_ = now_ms;

    // Issue #456: a REC or KEEP take the copier kept lands here, a step;
    // before the events, so its take event is read in this frame.
    (void)land_takes();

    const auto callbacks_before = state_.cpu.window_count;
    engine::Event e{};
    std::size_t drained = 0;
    while (engine_.pop_event(e)) {
        dirty |= fold_event(state_, e);
        if (tap_) {
            tap_(e);
        }
        ++drained;
    }
    last_drained_ = drained;
    history_.tick(); // issue #451: an idle run closes, a waiting undo goes, the guard runs
    // Issue #455: a note SET ROOT took, applied here: a step when it lands.
    if (const auto root = engine_.pending_root()) {
        SetHistory::Transaction step(history_, sound_undo_label("SET ROOT", root->track, root->sound),
                                     UndoScope::of_track(root->track));
        (void)engine_.apply_pending_root();
    }

    // CPU: the worst of each second; its mean for the alarm (issue #79).
    auto& cpu = state_.cpu;
    if (demo_device_) { // --demo-device (issue #384): one made-up callback per frame
        const float load = demo_device::load(now_ms / 1000.0);
        cpu.last = load;
        cpu.window_worst = std::max(cpu.window_worst, load);
        cpu.window_sum += static_cast<double>(load);
        ++cpu.window_count;
    }
    // Dropouts: overruns plus the driver's xruns. They count once a device
    // has had callbacks for a full second: its first callbacks warm up
    // (caches, first touches), and its driver may report a start-up xrun
    // (issue #319).
    const std::uint64_t dropouts_seen = cpu.overruns + cpu.xruns;
    if (!device_warming_) {
        dropouts_ += dropouts_seen - dropouts_seen_;
    } else if (device_warm_start_ms_ < 0.0) {
        if (cpu.window_count > callbacks_before) {
            device_warm_start_ms_ = now_ms;
        }
    } else if (now_ms - device_warm_start_ms_ >= device_warm_ms) {
        device_warming_ = false;
    }
    dropouts_seen_ = dropouts_seen;
    if (cpu_window_start_ms_ < 0.0) {
        cpu_window_start_ms_ = now_ms;
    } else if (now_ms - cpu_window_start_ms_ >= cpu_window_ms) {
        const float mean =
            cpu.window_count > 0 ? static_cast<float>(cpu.window_sum / static_cast<double>(cpu.window_count)) : 0.0f;
        cpu.worst = cpu.window_worst;
        cpu.monitor.second(cpu.window_worst, mean);
        cpu.window_worst = 0.0f;
        cpu.window_sum = 0.0;
        cpu.window_count = 0;
        cpu_window_start_ms_ = now_ms;
        dirty |= dirty_cpu; // the readout and its history move on
    }
    {
        const auto level = cpu.monitor.level();
        const auto count = cpu.monitor.alarm_dropouts();
        cpu.monitor.dropouts(dropouts_);
        if (level != cpu.monitor.level() || count != cpu.monitor.alarm_dropouts()) {
            dirty |= dirty_cpu;
        }
    }
    // Issue #224: the SPECTRUM's taps, about 30 times a second.
    if (spectrum_.poll(now_ms)) {
        dirty |= dirty_spectrum;
    }
    dirty |= pending_dirty_;
    pending_dirty_ = dirty_none;
    const auto dropped = engine_.dropped_events();
    if (dropped != state_.cpu.dropped_events) {
        state_.cpu.dropped_events = dropped;
        dirty |= dirty_cpu;
    }

    // Values without events.
    const std::size_t count = std::min(engine_.track_count(), max_tracks);
    const std::size_t selected = engine_.selected_track();
    if (count != state_.track_count || selected != state_.selected) {
        state_.track_count = count;
        state_.selected = selected;
        dirty |= dirty_selection | dirty_tracks;
        sound_poll_ms_ = -1.0; // poll the new track's sound now
    }
    const bool master_clip = engine_.master_clip();
    if (master_clip != state_.master.clip) {
        state_.master.clip = master_clip;
        dirty |= dirty_master;
    }
    // The meter asked for (ADR 0323): set_beats_per_bar, or a set opened.
    if (const std::uint32_t meter = engine_.set_meter(); meter != state_.transport.set_beats_per_bar) {
        state_.transport.set_beats_per_bar = meter;
        dirty |= dirty_transport | dirty_clip_bar;
    }
    // The set's launch quantize (issue #371): the Q tile, the utility window, a set opened.
    if (const auto q = engine_.launch_quantize(); q != state_.transport.launch_quantize) {
        state_.transport.launch_quantize = q;
        dirty |= dirty_transport | dirty_clip_bar;
    }
    // A tempo per scene (issue #340): where the tempo is going, and the set's own.
    if (const double song = engine_.song_tempo_bpm(), own = engine_.set_tempo_bpm();
        song != state_.transport.song_tempo_bpm || own != state_.transport.own_tempo_bpm) {
        if (own != state_.transport.own_tempo_bpm && own == song) {
            state_.transport.tempo_bpm = own; // a set opened: shown at once, as by hand; not a ramp to it
        }
        state_.transport.song_tempo_bpm = song;
        state_.transport.own_tempo_bpm = own;
        dirty |= dirty_transport;
    }
    // CLICK (issue #78).
    {
        ClickView c;
        c.on = engine_.click_on();
        c.level_db = engine_.click_level_db();
        c.route_main = engine_.click_route() == engine::Engine::ClickRoute::main;
        c.on_cue = engine_.click_on_cue();
        c.count_in_bars = engine_.count_in_bars();
        c.count_in_left = engine_.count_in_beats_left();
        ClickView& s = state_.click;
        if (c.on != s.on || c.level_db != s.level_db || c.route_main != s.route_main || c.on_cue != s.on_cue ||
            c.count_in_bars != s.count_in_bars || c.count_in_left != s.count_in_left) {
            s = c;
            dirty |= dirty_click;
        }
    }
    // Per track, polled (the sound takes the shaper's lock, the source the
    // tracks' lock) on selection and four times a second: whether it has a
    // sound (a kept take sets it at once, fold_event), MUTE, the source and
    // its monitor (issue #80: the TRACKS row shows every track).
    if (sound_poll_ms_ < 0.0 || now_ms - sound_poll_ms_ >= sound_poll_ms) {
        sound_poll_ms_ = now_ms;
        for (std::size_t t = 0; t < count; ++t) {
            auto& track = state_.tracks[t];
            // Issue #169: an oscillator A plays with no sample; its wave from
            // the zone, copied only when the zone's serial moved.
            const auto osc = poll_osc_wave(t);
            const bool keymap = keymap_[t]; // issue #199: polled with the wave
            const bool speech = speech_[t]; // issue #353
            const bool has =
                engine_.playing_sound(t, engine::SoundSlot::a) != nullptr || osc != engine::OscWave::none || keymap ||
                speech;
            const bool mute = engine_.track_channel(t).mute;
            const bool solo = engine_.track_solo(t);
            const auto status = engine_.track_status(t);
            if (has != track.has_sound || mute != track.mute || solo != track.solo ||
                !(status.source == track.source) || status.monitor != track.monitor || osc != track.osc_wave ||
                keymap != track.keymap || speech != track.speech) {
                track.has_sound = has;
                track.osc_wave = osc;
                track.keymap = keymap;
                track.speech = speech;
                track.mute = mute;
                track.solo = solo;
                track.source = status.source;
                track.monitor = status.monitor;
                dirty |= dirty_tracks;
            }
        }
        dirty |= poll_take_length();
    }
    // The selected track's zone (issue #82): a serial read every frame (no
    // lock); the zone is copied (the shaper's lock) only when it moved.
    dirty |= poll_shape();
    // Issue #83: the keys of its sounds (two short locks of the shaper).
    dirty |= poll_keys();
    // Issue #189: STRETCHING... of a KEEP PITCH sound (only for one).
    dirty |= poll_stretch();
    // Issue #84: its MIDI FX chain (the chain's short lock).
    dirty |= poll_midi_fx();
    // Issue #86: its TRACK FX chain (the chain's short lock), COMP, channel
    // and CUE (atomics).
    dirty |= poll_track_fx();
    // Issue #87: the MASTER tab's settings (atomics).
    dirty |= poll_master_tab();
    // Issue #120: the modulator bank, the readout's outputs and the traces.
    dirty |= poll_modulators(now_ms);
    // Issue #88: the SCENES view's scenes, launch state, track clips and clips.
    {
        const auto scenes = poll_scenes(now_ms);
        dirty |= scenes;
        // Issue #146: the SONG CHAIN's steps (their lengths follow the scenes).
        dirty |= poll_chain(scenes != dirty_none);
    }
    // Issue #85: ● REC's passes go into their clips (at least once a bar,
    // 0069), then the CLIP BAR's clip.
    {
        // Issue #459: the versions a pass publishes as it loops aren't steps;
        // the pass is one when it lands (pass_landed).
        SetHistory::NotAStep recording(history_);
        passes_ = engine_.update_recording();
    }
    for (const auto& pass : passes_) {
        pass_landed(pass);
    }
    if (!passes_.empty()) {
        dirty |= dirty_clip_bar;
    }
    dirty |= poll_clip_bar(now_ms, !passes_.empty());
    if (overlay_) {
        overlay_(state_, now_ms);
        dirty |= dirty_tracks | dirty_meters;
    }
    return dirty;
}

bool ViewModel::set_track_mute(std::size_t track, bool on)
{
    SetHistory::NotAStep live(history_); // ADR 0477 item 6: played live, not a step
    if (track >= max_tracks || !engine_.set_track_mute(track, on)) {
        return false;
    }
    state_.tracks[track].mute = on;
    pending_dirty_ |= dirty_tracks;
    track_fx_changed(track); // the TRACK FX tab's MUTE (issue #86)
    return true;
}

bool ViewModel::set_track_solo(std::size_t track, bool on)
{
    SetHistory::NotAStep live(history_); // ADR 0477 item 6: played live, not a step
    if (track >= max_tracks || !engine_.set_track_solo(track, on)) {
        return false;
    }
    state_.tracks[track].solo = on;
    pending_dirty_ |= dirty_tracks;
    // The TRACK FX tab's SOLO, and MASTER's (a solo silences the others).
    if (state_.selected < max_tracks) {
        pending_dirty_ |= poll_track_fx();
    }
    pending_dirty_ |= poll_master_tab();
    return true;
}

bool ViewModel::set_track_mute_solo(std::size_t track, MuteSolo state)
{
    if (track >= max_tracks) {
        return false;
    }
    const bool mute = state == MuteSolo::mute;
    const bool solo = state == MuteSolo::solo;
    const auto& t = state_.tracks[track];
    bool ok = true;
    // MUTE -> SOLO: solo on before mute off (muted and soloed is silent),
    // never a moment with every track heard.
    if (solo && !t.solo) {
        ok = set_track_solo(track, true) && ok;
    }
    if (mute && !t.mute) {
        ok = set_track_mute(track, true) && ok;
    }
    if (!mute && t.mute) {
        ok = set_track_mute(track, false) && ok;
    }
    if (!solo && t.solo) {
        ok = set_track_solo(track, false) && ok;
    }
    return ok;
}

bool ViewModel::cycle_track_mute_solo(std::size_t track)
{
    if (track >= max_tracks) {
        return false;
    }
    const auto& t = state_.tracks[track];
    return set_track_mute_solo(track, next_mute_solo(mute_solo_of(t.mute, t.solo)));
}

bool ViewModel::set_track_source(std::size_t track, const engine::TrackSource& source)
{
    if (track >= max_tracks || !engine_.set_track_source(track, source)) {
        return false;
    }
    state_.tracks[track].source = source;
    pending_dirty_ |= dirty_tracks;
    return true;
}

bool ViewModel::set_track_monitor(std::size_t track, bool on)
{
    if (track >= max_tracks || !engine_.set_track_monitor(track, on)) {
        return false;
    }
    state_.tracks[track].monitor = on;
    pending_dirty_ |= dirty_tracks;
    return true;
}

bool ViewModel::stop_track_clip(std::size_t track)
{
    if (track >= max_tracks) {
        return false;
    }
    return send_(engine::Command::make_play_clip(static_cast<std::uint8_t>(track), 0));
}

bool ViewModel::delete_track(std::size_t track)
{
    if (track >= max_tracks || track >= engine_.track_count()) {
        return false;
    }
    // The track goes quiet, stops listening and loses its sound (issue #92),
    // and everything else it held (issue #172): its engine track is free for
    // the next + ADD, clean. Issue #458: one step of the set's UNDO with all
    // it changes (the row's part when the row's edit wraps it).
    SetHistory::Transaction step(history_, track_undo_label("DELETE TRACK", track), UndoScope::of_whole_track(track));
    reset_track(track);
    return true;
}

bool ViewModel::new_track(std::size_t track)
{
    if (track >= max_tracks || track >= engine_.track_count()) {
        return false;
    }
    // Clean, whatever the engine track held (a set saved before issue #172
    // may keep a deleted track's settings), then listening on IN 1-2 (0052).
    // Issue #458: a step (what a reset cleared comes back with its undo).
    SetHistory::Transaction step(history_, track_undo_label("ADD TRACK", track), UndoScope::of_whole_track(track));
    reset_track(track);
    (void)set_track_source(track, engine::TrackSource::stereo(0));
    return true;
}

engine::Engine::DuplicateTrackResult ViewModel::duplicate_track(std::size_t src, std::size_t dst)
{
    engine::Engine::DuplicateTrackResult result;
    if (src >= max_tracks || dst >= max_tracks) {
        result.error = engine::Engine::DuplicateError::out_of_range;
        return result;
    }
    // Issue #458: one step: the copy's instrument, channel, clips, scene
    // slots and modulation (and the row's part when the row's edit wraps it).
    SetHistory::Transaction step(history_, track_undo_label("DUPLICATE TRACK", src), UndoScope::of_whole_track(dst));
    result = engine_.duplicate_track(src, dst);
    if (!result.ok && result.error != engine::Engine::DuplicateError::queue_full) {
        return result; // refused: nothing changed
    }
    // Shown at once (the polls confirm it): the copy has src's sound, source
    // and monitor, MUTED, not SOLO.
    const TrackView& from = state_.tracks[src];
    auto& view = state_.tracks[dst];
    view.has_sound = from.has_sound;
    view.osc_wave = from.osc_wave;
    view.keymap = from.keymap;
    view.speech = from.speech;
    view.source = engine_.track_status(dst).source;
    view.monitor = engine_.track_status(dst).monitor;
    view.mute = true;
    view.solo = false;
    view.clip_latched = false;
    osc_polled_[dst] = false; // its zone is new: the wave and keymap polled again
    sound_poll_ms_ = -1.0;    // and its sound with the next update
    pending_dirty_ |= dirty_tracks | dirty_meters | dirty_scenes | dirty_modulators;
    track_fx_changed(dst);
    midi_fx_changed(dst);
    return result;
}

void ViewModel::reset_track(std::size_t track)
{
    // Called inside the step of a delete or + ADD (issue #458).
    (void)stop_track_clip(track); // through the sink, as the row's other commands
    (void)engine_.reset_track(track);
    // Shown at once; the polls confirm it.
    auto& view = state_.tracks[track];
    view.has_sound = false;
    view.osc_wave = engine::OscWave::none;
    view.keymap = false;
    view.speech = false;
    view.mute = false;
    view.solo = false;
    view.monitor = false;
    view.source = engine::TrackSource::none();
    view.clip_latched = false;
    pending_dirty_ |= dirty_tracks | dirty_meters | dirty_scenes;
    track_fx_changed(track);
    midi_fx_changed(track);
}

void ViewModel::report_input_channels(int channels)
{
    if (channels != state_.input_channels) {
        state_.input_channels = channels;
        pending_dirty_ |= dirty_tracks;
    }
}

void ViewModel::report_input_refused(bool refused)
{
    if (refused != state_.input_refused) {
        state_.input_refused = refused;
        pending_dirty_ |= dirty_tracks;
    }
}

bool ViewModel::play()
{
    return send_(engine::Command::make_transport(engine::TransportAction::start));
}

bool ViewModel::stop()
{
    return send_(engine::Command::make_transport(engine::TransportAction::stop));
}

bool ViewModel::toggle_play()
{
    return state_.transport.playing || state_.transport.armed ? stop() : play();
}

namespace {

// Issue #451: the undo steps' labels, in the app's style.
std::string tempo_label(double bpm)
{
    char text[32];
    (void)std::snprintf(text, sizeof text, "TEMPO %.2f", bpm);
    return text;
}

std::string_view on_off(bool on) noexcept { return on ? " ON" : " OFF"; }

std::string_view quantize_word(engine::LaunchQuantize q) noexcept
{
    switch (q) {
    case engine::LaunchQuantize::beat: return "BEAT";
    case engine::LaunchQuantize::immediate: return "NOW";
    case engine::LaunchQuantize::bar:
    case engine::LaunchQuantize::project: break;
    }
    return "BAR";
}

std::string_view comp_word(engine::CompParam p) noexcept
{
    switch (p) {
    case engine::CompParam::threshold: return "THRESHOLD";
    case engine::CompParam::ratio: return "RATIO";
    case engine::CompParam::attack: return "ATTACK";
    case engine::CompParam::release: return "RELEASE";
    case engine::CompParam::makeup: return "MAKEUP";
    case engine::CompParam::knee: return "KNEE";
    }
    return "";
}

std::string_view limit_word(engine::LimitParam p) noexcept
{
    switch (p) {
    case engine::LimitParam::ceiling: return "CEILING";
    case engine::LimitParam::release: return "RELEASE";
    case engine::LimitParam::lookahead: return "LOOKAHEAD";
    }
    return "";
}

std::string join(std::string_view a, std::string_view b, std::string_view c = {})
{
    std::string s;
    s.reserve(a.size() + b.size() + c.size());
    s.append(a).append(b).append(c);
    return s;
}

// Issue #452: "T05", "T05 FX2".
std::string track_word(std::size_t track)
{
    char text[16];
    (void)std::snprintf(text, sizeof text, "T%02u", static_cast<unsigned>(track + 1));
    return text;
}

std::string fx_slot_word(std::size_t track, std::size_t slot)
{
    char text[24];
    (void)std::snprintf(text, sizeof text, "T%02u FX%u", static_cast<unsigned>(track + 1),
                        static_cast<unsigned>(slot + 1));
    return text;
}

} // namespace

bool ViewModel::set_tempo(double bpm, TempoBy by)
{
    const double clamped = std::clamp(bpm, 20.0, 300.0); // 0070: 20.00-300.00
    // Issue #451 (ADR 0477 item 6): TAP is a move played live, not a step; a
    // typed tempo is a step of its own; - / + runs fold into one.
    std::optional<SetHistory::NotAStep> live;
    std::optional<SetHistory::Transaction> step;
    if (by == TempoBy::tap) {
        live.emplace(history_);
    } else {
        step.emplace(history_, tempo_label(clamped), UndoScope::of_transport(),
                     by == TempoBy::plus_minus ? merge_key("tempo") : 0);
    }
    if (!send_(engine::Command::make_set_tempo(clamped))) {
        return false;
    }
    // Shown at once (0070), before the engine's transport event confirms it.
    state_.transport.tempo_bpm = clamped;
    state_.transport.song_tempo_bpm = clamped; // a tempo by hand ends a scene's ramp (ADR 0394)
    state_.transport.own_tempo_bpm = clamped;
    pending_dirty_ |= dirty_transport;
    return true;
}

bool ViewModel::set_beats_per_bar(std::uint32_t beats_per_bar)
{
    // ADR 0323: 3/4 or 4/4, from the grid's next bar line; shown at once as
    // the meter asked for (pending until the bar line).
    SetHistory::Transaction step(history_, beats_per_bar == 3 ? "METER 3/4" : "METER 4/4", UndoScope::of_transport());
    if (!engine::valid_beats_per_bar(beats_per_bar) || !send_(engine::Command::make_set_beats_per_bar(beats_per_bar))) {
        return false;
    }
    state_.transport.set_beats_per_bar = beats_per_bar;
    pending_dirty_ |= dirty_transport | dirty_clip_bar;
    return true;
}

void ViewModel::set_add_last_bars(std::uint32_t bars)
{
    const std::uint32_t n = engine::add_last_length_or_default(bars);
    SetHistory::Transaction step(history_, "ADD LAST " + std::to_string(n) + (n == 1 ? " BAR" : " BARS"),
                                 UndoScope::of_transport());
    engine_.set_add_last_bars(bars);
}

void ViewModel::set_launch_quantize(engine::LaunchQuantize quantize)
{
    SetHistory::Transaction step(history_, join("LAUNCH Q ", quantize_word(quantize)), UndoScope::of_transport());
    engine_.set_launch_quantize(quantize); // control thread: an atomic, bumps the set's revision on a change
    if (const auto q = engine_.launch_quantize(); q != state_.transport.launch_quantize) {
        state_.transport.launch_quantize = q;
        pending_dirty_ |= dirty_transport | dirty_clip_bar; // the CLIP BAR's GLOBAL follows it
    }
}

void ViewModel::report_xruns(int total, std::uint64_t device_start)
{
    auto& cpu = state_.cpu;
    // A device started, or its count restarted: it warms up again, and its
    // first reading is the new base (issue #319).
    if (device_start != device_start_ || (have_xruns_ && total >= 0 && total < last_xruns_)) {
        device_start_ = device_start;
        device_warming_ = true;
        device_warm_start_ms_ = -1.0;
        have_xruns_ = false;
    }
    if (total < 0) {
        cpu.xruns_reported = false;
        have_xruns_ = false;
        return;
    }
    cpu.xruns_reported = true;
    if (have_xruns_) {
        cpu.xruns += static_cast<std::uint64_t>(total - last_xruns_);
    }
    have_xruns_ = true;
    last_xruns_ = total;
}

void ViewModel::clear_cpu_alarm()
{
    state_.cpu.monitor.clear();
    pending_dirty_ |= dirty_cpu;
}

bool ViewModel::select_track(std::size_t track)
{
    return engine_.select_track(track);
}

void ViewModel::set_opened()
{
    clip_bar_ = ClipBarView{};
    launched_track_ = ~std::size_t{0};
    launched_clip_ = engine::no_clip;
    scenes_polled_ = false;
    usage_poll_ms_ = -1.0;
    heard_poll_ms_ = -1.0;
    scene_clips_poll_ms_ = -1.0;
    sound_poll_ms_ = -1.0;
    pending_dirty_ = ~0u;
}

bool ViewModel::panic(bool hold)
{
    return send_(engine::Command::make_panic(hold));
}

void ViewModel::clear_master_clip()
{
    engine_.clear_master_clip();
}

void ViewModel::set_click_on(bool on)
{
    engine_.set_click_on(on);
}

void ViewModel::toggle_click()
{
    engine_.set_click_on(!engine_.click_on());
}

bool ViewModel::set_click_level_db(float db)
{
    return engine_.set_click_level_db(db);
}

void ViewModel::set_click_route_main(bool main)
{
    engine_.set_click_route(main ? engine::Engine::ClickRoute::main : engine::Engine::ClickRoute::cue);
}

bool ViewModel::set_count_in_bars(std::uint32_t bars)
{
    return engine_.set_count_in_bars(bars);
}

} // namespace pun::ui

namespace pun::ui {

std::uint32_t ViewModel::poll_take_length()
{
    TakeLengthView v;
    const std::size_t track = state_.selected;
    v.chosen = engine_.take_length(track);
    v.effective = engine_.effective_take_length(track);
    for (std::size_t i = 0; i < engine::take_lengths.size(); ++i) {
        const auto check = engine_.check_take_length(engine::take_lengths[i]);
        v.fits[i] = check.fits;
        v.reasons[i] = check.reason();
    }
    v.limit_seconds = engine_.take_limit_seconds();
    v.sample_rate = engine_.sample_rate() > 0.0 ? engine_.sample_rate() : 48000.0;
    if (v == state_.take_length) {
        return dirty_none;
    }
    state_.take_length = std::move(v);
    return dirty_tracks;
}

bool ViewModel::press_stop(std::size_t track, engine::SoundSlot into)
{
    if (track >= max_tracks || track >= engine_.track_count()) {
        return false;
    }
    return send_(
        engine::Command::make_stop_take(static_cast<std::uint32_t>(track), 0, static_cast<std::uint8_t>(into)));
}

bool ViewModel::press_keep(std::size_t track, std::uint32_t bars, engine::SoundSlot into)
{
    if (track >= max_tracks || track >= engine_.track_count() || !engine::is_take_length(bars)) {
        return false;
    }
    // The KEEP tile SHAPE lights while armed: A's or B's (issue #102).
    state_.tracks[track].take_keep_into = into == engine::SoundSlot::b ? 1 : 0;
    return send_(engine::Command::make_stop_take(static_cast<std::uint32_t>(track), 0,
                                                 static_cast<std::uint8_t>(into), static_cast<std::uint8_t>(bars)));
}

bool ViewModel::press_take_rec(std::size_t track, engine::SoundSlot into)
{
    if (track >= max_tracks || track >= engine_.track_count()) {
        return false;
    }
    return send_(engine::Command::make_take_rec(static_cast<std::uint32_t>(track), 0, static_cast<std::uint8_t>(into)));
}

std::size_t ViewModel::land_takes()
{
    std::size_t landed = 0;
    while (const auto take = engine_.pending_take()) {
        SetHistory::Transaction step(history_, sound_undo_label("TAKE", take->track, take->into),
                                     UndoScope::of_track(take->track));
        if (!engine_.apply_pending_take()) {
            break;
        }
        ++landed;
    }
    return landed;
}

engine::TakeLengthCheck ViewModel::set_take_length(std::size_t track, std::uint32_t bars)
{
    if (track >= max_tracks) {
        return {};
    }
    const auto check = engine_.set_take_length(track, bars);
    if (track == state_.selected) {
        pending_dirty_ |= poll_take_length(); // shown at once
    }
    return check;
}

bool ViewModel::publish_sound(std::size_t track, std::unique_ptr<const engine::ProjectSnapshot> snapshot)
{
    if (track >= max_tracks || track >= engine_.track_count() || snapshot == nullptr) {
        return false;
    }
    const auto osc = snapshot->zone.osc.wave; // issue #169
    const bool keymap = engine::keymap_of(snapshot->zone, engine::SoundSlot::a) != nullptr; // issue #199
    const bool speech = engine::speech_of(snapshot->zone, engine::SoundSlot::a) != nullptr; // issue #353
    const bool sound = snapshot->zone.sample != nullptr || snapshot->zone.source != nullptr ||
                       snapshot->zone.osc.on() || keymap || snapshot->zone.speech != nullptr; // issue #350
    // Issue #456: a step of the track's instrument (a caller names it in an
    // outer transaction).
    SetHistory::Transaction step(history_, track_undo_label("LOAD", track), UndoScope::of_track(track));
    engine_.publish(track, std::move(snapshot));
    state_.tracks[track].has_sound = sound;
    state_.tracks[track].osc_wave = osc;
    state_.tracks[track].keymap = keymap;
    state_.tracks[track].speech = speech;
    pending_dirty_ |= dirty_tracks;
    return true;
}

engine::OscWave ViewModel::poll_osc_wave(std::size_t track)
{
    if (track >= max_tracks) {
        return engine::OscWave::none;
    }
    const std::uint64_t serial = engine_.track_zone_serial(track);
    if (!osc_polled_[track] || serial != osc_serial_[track]) {
        const auto zone = engine_.track_zone(track);
        osc_wave_[track] = zone ? zone->osc.wave : engine::OscWave::none;
        keymap_[track] = zone && engine::keymap_of(*zone, engine::SoundSlot::a) != nullptr; // issue #199
        speech_[track] = zone && engine::speech_of(*zone, engine::SoundSlot::a) != nullptr; // issue #353
        osc_serial_[track] = serial;
        osc_polled_[track] = true;
    }
    return osc_wave_[track];
}

bool ViewModel::publish_zone(std::size_t track, const engine::SamplerZone& zone)
{
    if (track >= max_tracks || track >= engine_.track_count()) {
        return false;
    }
    // Issue #455: a step of the track's instrument (an edit names it better
    // in an outer transaction: SHAPE's control, handle or marker).
    SetHistory::Transaction step(history_, track_undo_label("SOUND", track), UndoScope::of_track(track));
    auto snapshot = std::make_unique<engine::ProjectSnapshot>();
    snapshot->master_gain = engine_.master_gain(); // the master stays (as a load, 0108)
    snapshot->zone = zone;
    engine_.publish(track, std::move(snapshot));
    if (track == shape_.track) {
        // Shown at once; the engine's serial has moved, so the next poll
        // does not copy it back.
        shape_.zone = zone;
        shape_.has_zone = true;
        shape_.serial = engine_.track_zone_serial(track);
        if (zone.speech != nullptr || zone.b.speech != nullptr) {
            // Issue #354: the engine gave it the renders it had; without
            // them here the words would wait for ever.
            if (const auto given = engine_.track_zone(track)) {
                shape_.zone.speech = given->speech;
                shape_.zone.b.speech = given->b.speech;
            }
        }
        pending_dirty_ |= dirty_shape;
        pending_dirty_ |= given_root();
    }
    show_track_sound(track, zone);
    return true;
}

void ViewModel::show_track_sound(std::size_t track, const engine::SamplerZone& zone)
{
    if (track >= max_tracks) {
        return;
    }
    const bool keymap = engine::keymap_of(zone, engine::SoundSlot::a) != nullptr; // issue #199
    state_.tracks[track].has_sound = zone.sample != nullptr || zone.source != nullptr || zone.osc.on() || keymap ||
                                     zone.speech != nullptr; // issue #350
    state_.tracks[track].osc_wave = zone.osc.wave; // issue #169
    state_.tracks[track].keymap = keymap;
    state_.tracks[track].speech = engine::speech_of(zone, engine::SoundSlot::a) != nullptr; // issue #353
    pending_dirty_ |= dirty_tracks;
}

bool ViewModel::play_note(std::size_t track, std::uint8_t note, float velocity, bool on)
{
    if (track >= max_tracks || track >= engine_.track_count() || !send_) {
        return false;
    }
    const auto t = static_cast<std::uint8_t>(track);
    const auto n = static_cast<std::uint8_t>(note & 127);
    return send_(on ? engine::Command::make_note_on(n, std::clamp(velocity, 0.0f, 1.0f), 0, t)
                    : engine::Command::make_note_off(n, 0, t));
}

bool ViewModel::make_osc(std::size_t track, engine::SoundSlot slot)
{
    if (track >= max_tracks || track >= engine_.track_count()) {
        return false;
    }
    SetHistory::Transaction step(history_, sound_undo_label("OSC", track, slot), UndoScope::of_track(track));
    return publish_zone(track, with_osc(engine_.track_zone(track).value_or(engine::SamplerZone{}), slot));
}

bool ViewModel::make_speech(std::size_t track, engine::SoundSlot slot)
{
    if (track >= max_tracks || track >= engine_.track_count()) {
        return false;
    }
    SetHistory::Transaction step(history_, sound_undo_label("SPEECH", track, slot), UndoScope::of_track(track));
    return publish_zone(track, with_speech(engine_.track_zone(track).value_or(engine::SamplerZone{}), slot));
}

bool ViewModel::edit_speech(std::size_t track, engine::SoundSlot slot,
                            const std::function<void(engine::SpeechSettings&)>& change)
{
    if (track >= max_tracks || track >= engine_.track_count()) {
        return false;
    }
    auto zone = engine_.track_zone(track);
    if (!zone || engine::speech_of(*zone, slot) == nullptr) {
        return false;
    }
    auto& speech = slot == engine::SoundSlot::b ? zone->b.speech : zone->speech;
    engine::SpeechSettings s = speech->settings();
    change(s);
    engine::clamp_speech(s);
    if (s == speech->settings()) {
        return false;
    }
    // Issue #418 (ADR 0433 decision 8): a voice of the other kind; the
    // movement controls still at the old kind's settings take the new one's.
    move_speech_kind(slot == engine::SoundSlot::b ? zone->b.speech_controls : zone->speech_controls,
                     speech_voice_kind(speech->settings().voice), speech_voice_kind(s.voice));
    speech = engine::SpeechSound::with_settings(speech, std::move(s));
    SetHistory::Transaction step(history_, sound_undo_label("SPEECH", track, slot), UndoScope::of_track(track));
    return publish_zone(track, *zone);
}

std::string ViewModel::clip_speech(std::size_t track) const
{
    if (track >= engine_.track_count()) {
        return {};
    }
    const auto id = engine_.current_track_clip(track).playing;
    const auto clip = id != engine::no_clip ? engine_.clip_store().get(id) : nullptr;
    return clip != nullptr && engine::speech_text_id(clip->contents().text) != 0 ? clip->contents().text : std::string();
}

std::vector<engine::SpeechRequest> ViewModel::missing_speech() const
{
    auto out = engine_.missing_speech();
    if (clip_bar_.shown && shape_.has_zone && shape_.track == state_.selected) {
        const std::string& text = clip_bar_.shown->contents().text;
        for (const auto slot : {engine::SoundSlot::a, engine::SoundSlot::b}) {
            const auto* s = engine::speech_of(shape_.zone, slot);
            if (s == nullptr || engine::speech_text_id(text) == 0 || s->render_of(text) != nullptr) {
                continue;
            }
            auto request = engine::speech_request(s->settings(), text);
            if (std::find(out.begin(), out.end(), request) == out.end()) {
                out.insert(out.begin(), std::move(request)); // looked at: the first
            }
        }
    }
    return out;
}

void ViewModel::add_speech(const engine::SpeechRequest& request,
                           const std::shared_ptr<const engine::SpeechAudio>& speech)
{
    (void)engine_.add_speech(request, speech);
}

TrackSound ViewModel::track_sound(std::size_t track) const
{
    TrackSound s;
    if (track < max_tracks && track < engine_.track_count()) {
        s.track = engine_.capture_track(track);
        s.channel = engine_.capture_channel(track);
    }
    s.modulators = engine_.capture_modulators();
    return s;
}

bool ViewModel::apply_track_sound(std::size_t track, const TrackSound& sound)
{
    if (track >= max_tracks || track >= engine_.track_count()) {
        return false;
    }
    // Issue #456: one step of what it sets: the track's instrument, its
    // chains and the modulator bank (a caller names it in an outer
    // transaction: the picker's sound, FROM SET's copy).
    UndoScope scope = UndoScope::of_track(track);
    scope |= UndoScope::of_channel_fx(track); // the chains (#452's scope) and the bank
    SetHistory::Transaction step(history_, track_undo_label("SOUND", track), scope);
    bool ok = engine_.restore_track(track, sound.track);
    // Only the chains: the rest of the channel is the player's.
    engine::SetChannel channel = engine_.capture_channel(track);
    channel.fx = sound.channel.fx;
    channel.midi_fx = sound.channel.midi_fx;
    ok = engine_.restore_track_channel(track, channel) && ok;
    ok = engine_.restore_modulator_bank(sound.modulators) && ok;
    // Shown at once (the polls confirm it).
    const auto zone = engine_.track_zone(track).value_or(engine::SamplerZone{});
    const bool keymap = engine::keymap_of(zone, engine::SoundSlot::a) != nullptr; // issue #199
    state_.tracks[track].has_sound = zone.sample != nullptr || zone.source != nullptr || zone.osc.on() || keymap ||
                                     zone.speech != nullptr; // issue #350
    state_.tracks[track].osc_wave = zone.osc.wave;
    state_.tracks[track].keymap = keymap;
    state_.tracks[track].speech = engine::speech_of(zone, engine::SoundSlot::a) != nullptr; // issue #353
    if (track == shape_.track) {
        shape_.zone = zone;
        shape_.has_zone = true;
        shape_.serial = engine_.track_zone_serial(track);
        pending_dirty_ |= dirty_shape;
        pending_dirty_ |= given_root();
    }
    pending_dirty_ |= dirty_tracks | dirty_modulators;
    track_fx_changed(track);
    midi_fx_changed(track);
    return ok;
}

bool ViewModel::apply_track_channel(std::size_t track, const engine::SetChannel& channel)
{
    if (track >= max_tracks || track >= engine_.track_count()) {
        return false;
    }
    // Issue #461: a step of the channel (FROM SET names it in its copy's
    // outer transaction).
    SetHistory::Transaction step(history_, track_undo_label("CHANNEL", track), UndoScope::of_channel(track));
    const bool ok = engine_.restore_track_channel(track, channel);
    pending_dirty_ |= dirty_tracks;
    track_fx_changed(track);
    midi_fx_changed(track);
    return ok;
}

bool ViewModel::remove_unused_clip(engine::ClipId clip)
{
    if (engine_.clip_store().get(clip) == nullptr || engine_.clip_recording(clip) ||
        engine_.clip_usage(clip).uses() != 0) {
        return false;
    }
    // Issue #461: a step of the clips (its undo brings the clip back under
    // its id).
    SetHistory::Transaction step(history_, clip_step_label("REMOVE", clip), UndoScope::of_clips());
    if (!engine_.clip_store().remove(clip)) {
        return false;
    }
    refresh_scenes();
    refresh_scene_clips();
    pending_dirty_ |= dirty_scenes | dirty_clip_bar;
    return true;
}

bool ViewModel::sync_audition()
{
    // An audition of a track no longer selected stops (issue #106).
    if (const auto& w = audition_.wanted(); w && w->track != state_.selected) {
        audition_.release();
    }
    struct Port final : AuditionPort {
        engine::Engine& engine;
        explicit Port(engine::Engine& e) : engine(e) {}
        bool start(std::size_t track, engine::SoundSlot sound, const engine::AuditionRegion& region) override
        {
            return engine.start_audition(track, sound, region);
        }
        bool move(std::int64_t start, std::int64_t end) override { return engine.move_audition(start, end); }
        bool stop() override { return engine.stop_audition(); }
    } port(engine_);
    return audition_.apply(port);
}

bool ViewModel::audition_playing() const noexcept
{
    return engine_.audition_playing();
}

bool ViewModel::audition_on_cue() const noexcept
{
    return engine_.audition_on_cue();
}

std::uint32_t ViewModel::poll_shape()
{
    const std::size_t track = state_.selected;
    const std::uint64_t serial = engine_.track_zone_serial(track);
    if (track == shape_.track && serial == shape_.serial) {
        return dirty_none;
    }
    auto zone = engine_.track_zone(track);
    shape_.track = track;
    shape_.serial = serial;
    shape_.has_zone = zone.has_value();
    shape_.zone = zone ? std::move(*zone) : engine::SamplerZone{};
    // A sound without a source (the engine's own test tone) never gets key
    // events: its root is the zone's, as given (issue #83: the TRACKS cell
    // and SHAPE showed TrackView's default, C3, for the tone's A3).
    return dirty_shape | given_root();
}

std::uint32_t ViewModel::given_root()
{
    const auto& z = shape_.zone;
    if (!shape_.has_zone || z.source != nullptr || z.sample == nullptr || shape_.track >= max_tracks) {
        return dirty_none;
    }
    auto& t = state_.tracks[shape_.track];
    t.root_note = z.root_key;
    t.root_cents = static_cast<float>(-z.fine_tune_cents);
    t.root_origin = engine::RootOrigin::given;
    return dirty_tracks;
}

} // namespace pun::ui

// ---------------------------------------------------------------------------
// Issue #83: SHAPE's ROOT and B

namespace pun::ui {

std::optional<engine::SamplerZone> ViewModel::track_zone(std::size_t track) const
{
    return engine_.track_zone(track);
}

std::uint32_t ViewModel::poll_keys()
{
    std::array<ShapeKey, 2> keys{};
    for (const auto sound : {engine::SoundSlot::a, engine::SoundSlot::b}) {
        const auto k = engine_.key_status(state_.selected, sound);
        auto& out = keys[static_cast<std::size_t>(sound)];
        out.keyed = k.keyed;
        out.analyzing = k.analyzing;
        out.armed = k.set_root_armed;
        out.origin = k.origin;
        out.note = k.root_note;
        out.cents = k.root_cents;
    }
    if (keys == shape_.keys) {
        return dirty_none;
    }
    shape_.keys = keys;
    return dirty_shape;
}

std::uint32_t ViewModel::poll_stretch()
{
    std::array<ShapeStretch, 2> stretch{};
    if (shape_.has_zone && shape_.track == state_.selected) {
        for (const auto sound : {engine::SoundSlot::a, engine::SoundSlot::b}) {
            const auto& z = shape_.zone;
            const bool b = sound == engine::SoundSlot::b;
            const auto& shape = b ? z.b.shape : z.shape;
            if ((b ? z.b.source : z.source) == nullptr || shape.mode != engine::TimeMode::bars || !shape.keep_pitch) {
                continue; // never stretched: no status to read
            }
            const auto st = engine_.shape_status(state_.selected, sound);
            auto& out = stretch[static_cast<std::size_t>(sound)];
            out.stretching = st.stretching;
            out.percent = st.stretching ? static_cast<int>(std::floor(std::clamp(st.stretch_progress, 0.0, 1.0) * 100.0))
                                        : 0;
        }
    }
    if (stretch == shape_.stretch) {
        return dirty_none;
    }
    shape_.stretch = stretch;
    return dirty_shape;
}

bool ViewModel::nudge_root(std::size_t track, engine::SoundSlot sound, int semitones)
{
    // Issue #455: a - / + run is one step (merged 500 ms after its last tap).
    SetHistory::Transaction step(history_, sound_undo_label("ROOT", track, sound), UndoScope::of_track(track),
                                 merge_key("shape.root", track, static_cast<std::uint64_t>(sound)));
    if (track >= max_tracks || !engine_.nudge_root(track, semitones, sound)) {
        return false;
    }
    pending_dirty_ |= poll_keys();
    return true;
}

bool ViewModel::set_root_cents(std::size_t track, engine::SoundSlot sound, double cents)
{
    SetHistory::Transaction step(history_, sound_undo_label("ROOT FINE", track, sound), UndoScope::of_track(track),
                                 merge_key("shape.root_fine", track, static_cast<std::uint64_t>(sound)));
    if (track >= max_tracks || !engine_.set_root_cents(track, cents, sound)) {
        return false;
    }
    pending_dirty_ |= poll_keys();
    return true;
}

void ViewModel::arm_set_root(engine::SoundSlot sound, bool armed)
{
    engine_.arm_set_root(armed, sound);
    pending_dirty_ |= poll_keys();
}

bool ViewModel::clear_root(std::size_t track, engine::SoundSlot sound)
{
    SetHistory::Transaction step(history_, sound_undo_label("ROOT DETECTED", track, sound), UndoScope::of_track(track));
    if (track >= max_tracks || !engine_.clear_root(track, sound)) {
        return false;
    }
    pending_dirty_ |= poll_keys();
    return true;
}

// ---------------------------------------------------------------------------
// MIDI FX (issue #84)

namespace {

bool same_chain(const engine::MidiFxChainStatus& a, const engine::MidiFxChainStatus& b) noexcept
{
    if (a.bypass != b.bypass) {
        return false;
    }
    for (std::size_t i = 0; i < engine::midi_fx_slot_count; ++i) {
        const auto& x = a.slots[i];
        const auto& y = b.slots[i];
        if (x.type != y.type || x.on != y.on || x.params.values != y.params.values) {
            return false;
        }
    }
    return true;
}

} // namespace

std::uint32_t ViewModel::poll_midi_fx()
{
    const std::size_t track = state_.selected;
    if (track >= max_tracks) {
        return dirty_none;
    }
    auto chain = engine_.track_midi_fx(track);
    if (track == midi_fx_.track && same_chain(chain, midi_fx_.chain)) {
        return dirty_none;
    }
    midi_fx_.track = track;
    midi_fx_.chain = chain;
    return dirty_midi_fx;
}

void ViewModel::midi_fx_changed(std::size_t track)
{
    if (track == state_.selected) {
        pending_dirty_ |= poll_midi_fx();
    }
}

engine::MidiFxChainStatus ViewModel::track_midi_fx(std::size_t track) const
{
    return track < max_tracks ? engine_.track_midi_fx(track) : engine::MidiFxChainStatus{};
}

void ViewModel::pack_midi_fx(std::size_t track)
{
    // Effects after an empty slot move left into it, in order (a move into
    // an empty slot keeps the running chain's order).
    auto chain = engine_.track_midi_fx(track);
    for (std::size_t i = 1; i < engine::midi_fx_slot_count; ++i) {
        std::size_t at = i;
        while (at > 0 && chain.slots[at].type != engine::MidiFxType::none &&
               chain.slots[at - 1].type == engine::MidiFxType::none) {
            if (!engine_.move_track_midi_fx(track, at, -1)) {
                break;
            }
            std::swap(chain.slots[at], chain.slots[at - 1]);
            --at;
        }
    }
}

// Issue #453 (ADR 0477): every MIDI FX edit below is a step of the set's
// UNDO. An effect added, replaced, removed (with the slots packed after it),
// duplicated or moved holds the modulators too (assignments are aimed at
// slots); a parameter merges by its target (track, slot, parameter).
namespace {

engine::MidiFxType midi_fx_type_at(const engine::Engine& e, std::size_t track, std::size_t slot)
{
    if (track >= e.track_count() || slot >= engine::midi_fx_slot_count) {
        return engine::MidiFxType::none;
    }
    return e.track_midi_fx(track).slots[slot].type;
}

// "T03 MFX2".
std::string midi_fx_slot_word(std::size_t track, std::size_t slot)
{
    char text[24];
    (void)std::snprintf(text, sizeof text, "T%02u MFX%u", static_cast<unsigned>(track + 1),
                        static_cast<unsigned>(slot + 1));
    return text;
}

// "ADD ARP T03 MFX1".
std::string midi_fx_edit_label(std::string_view what, engine::MidiFxType type, std::size_t track, std::size_t slot)
{
    return join(what, midi_fx_name(type), " " + midi_fx_slot_word(track, slot));
}

} // namespace

std::optional<std::size_t> ViewModel::add_midi_fx(std::size_t track, engine::MidiFxType type)
{
    // The chain is kept packed: the new effect goes after the ones there.
    std::size_t next = 0;
    if (track < engine_.track_count()) {
        const auto before = engine_.track_midi_fx(track);
        for (const auto& s : before.slots) {
            next += s.type != engine::MidiFxType::none ? 1u : 0u;
        }
    }
    SetHistory::Transaction step(history_, midi_fx_edit_label("ADD ", type, track, next),
                                 UndoScope::of_channel_fx(track));
    if (track >= max_tracks || !engine::valid_midi_fx_type(type)) {
        return std::nullopt;
    }
    pack_midi_fx(track);
    const auto chain = engine_.track_midi_fx(track);
    std::size_t slot = 0;
    while (slot < engine::midi_fx_slot_count && chain.slots[slot].type != engine::MidiFxType::none) {
        ++slot;
    }
    if (slot >= engine::midi_fx_slot_count || !engine_.set_track_midi_fx(track, slot, type)) {
        return std::nullopt;
    }
    midi_fx_changed(track);
    return slot;
}

bool ViewModel::replace_midi_fx(std::size_t track, std::size_t slot, engine::MidiFxType type)
{
    SetHistory::Transaction step(history_, midi_fx_edit_label("REPLACE WITH ", type, track, slot),
                                 UndoScope::of_channel_fx(track));
    if (track >= max_tracks || !engine::valid_midi_fx_type(type) || slot >= engine::midi_fx_slot_count ||
        engine_.track_midi_fx(track).slots[slot].type == engine::MidiFxType::none ||
        !engine_.set_track_midi_fx(track, slot, type)) {
        return false;
    }
    midi_fx_changed(track);
    return true;
}

bool ViewModel::remove_midi_fx(std::size_t track, std::size_t slot)
{
    // One step with the slots packed after it.
    SetHistory::Transaction step(history_,
                                 midi_fx_edit_label("REMOVE ", midi_fx_type_at(engine_, track, slot), track, slot),
                                 UndoScope::of_channel_fx(track));
    if (track >= max_tracks || !engine_.remove_track_midi_fx(track, slot)) {
        return false;
    }
    pack_midi_fx(track);
    midi_fx_changed(track);
    return true;
}

bool ViewModel::duplicate_midi_fx(std::size_t track, std::size_t slot)
{
    SetHistory::Transaction step(history_,
                                 midi_fx_edit_label("DUPLICATE ", midi_fx_type_at(engine_, track, slot), track, slot),
                                 UndoScope::of_channel_fx(track));
    if (track >= max_tracks || !engine_.duplicate_track_midi_fx(track, slot)) {
        return false;
    }
    midi_fx_changed(track);
    return true;
}

bool ViewModel::move_midi_fx(std::size_t track, std::size_t slot, int direction)
{
    // A run of moves on the track folds into one step; the label says where
    // the effect went last ("MOVE ARP T03 TO MFX2").
    const auto to = static_cast<std::ptrdiff_t>(slot) + direction;
    char where[32]; // room for any long long: GCC -Wformat-truncation
    (void)std::snprintf(where, sizeof where, " TO MFX%lld", static_cast<long long>(to + 1));
    SetHistory::Transaction step(history_,
                                 join("MOVE ", midi_fx_name(midi_fx_type_at(engine_, track, slot)),
                                      " " + track_word(track) + where),
                                 UndoScope::of_channel_fx(track), merge_key("midifx.move", track));
    if (track >= max_tracks || slot >= engine::midi_fx_slot_count) {
        return false;
    }
    // Only among the effects: never into an empty slot at the end.
    const auto chain = engine_.track_midi_fx(track);
    if (to < 0 || to >= static_cast<std::ptrdiff_t>(engine::midi_fx_slot_count) ||
        chain.slots[static_cast<std::size_t>(to)].type == engine::MidiFxType::none ||
        !engine_.move_track_midi_fx(track, slot, direction)) {
        return false;
    }
    midi_fx_changed(track);
    return true;
}

bool ViewModel::set_midi_fx_on(std::size_t track, std::size_t slot, bool on)
{
    SetHistory::Transaction step(
        history_, join(midi_fx_slot_word(track, slot) + " ", midi_fx_name(midi_fx_type_at(engine_, track, slot)),
                       on_off(on)),
        UndoScope::of_channel(track));
    if (track >= max_tracks || !engine_.set_track_midi_fx_on(track, slot, on)) {
        return false;
    }
    midi_fx_changed(track);
    return true;
}

bool ViewModel::set_midi_fx_param(std::size_t track, std::size_t slot, std::size_t index, float value)
{
    // "T03 MFX2 RATE", by its modulation target's name.
    SetHistory::Transaction step(
        history_,
        mod_target_name(engine::midi_fx_address(track, slot, index),
                        static_cast<std::uint8_t>(midi_fx_type_at(engine_, track, slot))),
        UndoScope::of_channel(track), merge_key("midifx.param", track, slot, index));
    if (track >= max_tracks || !engine_.set_track_midi_fx_param(track, slot, index, value)) {
        return false;
    }
    midi_fx_changed(track);
    return true;
}

bool ViewModel::set_midi_fx_bypass(std::size_t track, bool on)
{
    SetHistory::Transaction step(history_, join(track_word(track), " MIDI FX BYPASS", on_off(on)),
                                 UndoScope::of_channel(track));
    if (track >= max_tracks || !engine_.set_track_midi_fx_bypass(track, on)) {
        return false;
    }
    midi_fx_changed(track);
    return true;
}

// ---------------------------------------------------------------------------
// TRACK FX (issue #86)

namespace {

bool same_fx_chain(const engine::FxChainStatus& a, const engine::FxChainStatus& b) noexcept
{
    if (a.bypass != b.bypass) {
        return false;
    }
    for (std::size_t i = 0; i < engine::fx_slot_count; ++i) {
        const auto& x = a.slots[i];
        const auto& y = b.slots[i];
        if (x.type != y.type || x.on != y.on || x.mix != y.mix || x.params.values != y.params.values ||
            x.rate_source != y.rate_source) {
            return false;
        }
    }
    return true;
}

bool same_track_fx(const ViewModel::TrackFxView& a, const ViewModel::TrackFxView& b) noexcept
{
    return a.track == b.track && same_fx_chain(a.chain, b.chain) && a.comp.on == b.comp.on &&
           a.comp.auto_makeup == b.comp.auto_makeup && a.comp.params == b.comp.params &&
           a.comp.makeup_applied_db == b.comp.makeup_applied_db && a.channel.level_db == b.channel.level_db &&
           a.channel.pan == b.channel.pan && a.channel.mute == b.channel.mute &&
           a.cue == b.cue && a.cue_live == b.cue_live && a.solo == b.solo && a.any_solo == b.any_solo &&
           a.sample_rate == b.sample_rate;
}

} // namespace

ViewModel::TrackFxView ViewModel::track_fx_of(std::size_t track) const
{
    TrackFxView v;
    if (track >= max_tracks || track >= engine_.track_count()) {
        return v;
    }
    v.track = track;
    v.chain = engine_.track_fx(track);
    v.comp = engine_.track_comp(track);
    v.channel = engine_.track_channel(track);
    v.cue = engine_.track_cue(track);
    v.cue_live = engine_.cue_live();
    v.solo = engine_.track_solo(track);
    v.any_solo = engine_.any_track_solo();
    v.sample_rate = engine_.sample_rate() > 0.0 ? engine_.sample_rate() : 48000.0;
    return v;
}

double ViewModel::grid_beat_position() const noexcept
{
    return engine_.grid_beat_position();
}

std::uint32_t ViewModel::poll_track_fx()
{
    auto v = track_fx_of(state_.selected);
    if (same_track_fx(v, track_fx_)) {
        return dirty_none;
    }
    track_fx_ = std::move(v);
    return dirty_track_fx;
}

void ViewModel::track_fx_changed(std::size_t track)
{
    if (track == state_.selected) {
        pending_dirty_ |= poll_track_fx();
    }
    pending_dirty_ |= poll_master_tab(); // CUE shows in MASTER (issue #87)
}

// Issue #452 (ADR 0477): every TRACK FX and channel edit below is a step of
// the set's UNDO. An effect added, replaced, removed, duplicated or moved
// holds the modulators too (assignments are aimed at slots); a continuous
// control merges by its target (track, slot, parameter).
namespace {

engine::EffectType fx_type_at(const engine::Engine& e, std::size_t track, std::size_t slot)
{
    if (track >= e.track_count() || slot >= engine::fx_slot_count) {
        return engine::EffectType::none;
    }
    return e.track_fx(track).slots[slot].type;
}

std::string fx_param_word(const engine::Engine& e, std::size_t track, std::size_t slot, std::size_t param)
{
    return mod_target_name(engine::track_fx_address(track, slot, param),
                           static_cast<std::uint8_t>(fx_type_at(e, track, slot)));
}

} // namespace

bool ViewModel::set_track_fx(std::size_t track, std::size_t slot, engine::EffectType type)
{
    const bool replace = fx_type_at(engine_, track, slot) != engine::EffectType::none;
    SetHistory::Transaction step(history_,
                                 join(replace ? "REPLACE WITH " : "ADD ", track_fx_name(type), " " + fx_slot_word(track, slot)),
                                 UndoScope::of_channel_fx(track));
    if (track >= max_tracks || type == engine::EffectType::none || !engine_.set_track_fx(track, slot, type)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

bool ViewModel::remove_track_fx(std::size_t track, std::size_t slot)
{
    SetHistory::Transaction step(
        history_, join("REMOVE ", track_fx_name(fx_type_at(engine_, track, slot)), " " + fx_slot_word(track, slot)),
        UndoScope::of_channel_fx(track));
    if (track >= max_tracks || !engine_.remove_track_fx(track, slot)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

bool ViewModel::duplicate_track_fx(std::size_t track, std::size_t slot)
{
    SetHistory::Transaction step(
        history_, join("DUPLICATE ", track_fx_name(fx_type_at(engine_, track, slot)), " " + fx_slot_word(track, slot)),
        UndoScope::of_channel_fx(track));
    if (track >= max_tracks || !engine_.duplicate_track_fx(track, slot)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

bool ViewModel::move_track_fx(std::size_t track, std::size_t slot, int direction)
{
    // A run of moves on the track (◀ ◀ ◀ tapped, a key held) folds into one
    // step; the label says where the effect went last.
    const auto to = static_cast<long long>(slot) + direction;
    char where[32]; // room for any long long: GCC -Wformat-truncation
    (void)std::snprintf(where, sizeof where, " TO FX%lld", to + 1);
    SetHistory::Transaction step(history_,
                                 join("MOVE ", track_fx_name(fx_type_at(engine_, track, slot)),
                                      " " + track_word(track) + where),
                                 UndoScope::of_channel_fx(track), merge_key("trackfx.move", track));
    if (track >= max_tracks || !engine_.move_track_fx(track, slot, direction)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

bool ViewModel::set_track_fx_on(std::size_t track, std::size_t slot, bool on)
{
    SetHistory::Transaction step(
        history_, join(fx_slot_word(track, slot) + " ", track_fx_name(fx_type_at(engine_, track, slot)), on_off(on)),
        UndoScope::of_channel(track));
    if (track >= max_tracks || !engine_.set_track_fx_on(track, slot, on)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

bool ViewModel::set_track_fx_mix(std::size_t track, std::size_t slot, float mix)
{
    SetHistory::Transaction step(history_, fx_param_word(engine_, track, slot, engine::track_fx_mix_param),
                                 UndoScope::of_channel(track), merge_key("trackfx.mix", track, slot));
    if (track >= max_tracks || !engine_.set_track_fx_mix(track, slot, mix)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

bool ViewModel::set_track_fx_param(std::size_t track, std::size_t slot, std::size_t index, float value)
{
    SetHistory::Transaction step(history_, fx_param_word(engine_, track, slot, index), UndoScope::of_channel(track),
                                 merge_key("trackfx.param", track, slot, index));
    if (track >= max_tracks || !engine_.set_track_fx_param(track, slot, index, value)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

bool ViewModel::set_track_fx_rate_source(std::size_t track, std::size_t slot, std::size_t modulator)
{
    char m[16];
    (void)std::snprintf(m, sizeof m, " M%02u", static_cast<unsigned>(modulator + 1));
    SetHistory::Transaction step(history_, join(fx_slot_word(track, slot), " RATE MOD", m),
                                 UndoScope::of_channel(track));
    if (track >= max_tracks || !engine_.set_track_fx_rate_source(track, slot, modulator)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

bool ViewModel::set_track_fx_bypass(std::size_t track, bool on)
{
    SetHistory::Transaction step(history_, join(track_word(track), " TRACK FX BYPASS", on_off(on)),
                                 UndoScope::of_channel(track));
    if (track >= max_tracks || !engine_.set_track_fx_bypass(track, on)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

bool ViewModel::set_track_comp_on(std::size_t track, bool on)
{
    SetHistory::Transaction step(history_, join(track_word(track), " COMP", on_off(on)), UndoScope::of_channel(track));
    if (track >= max_tracks || !engine_.set_track_comp_on(track, on)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

bool ViewModel::set_track_comp_auto(std::size_t track, bool on)
{
    SetHistory::Transaction step(history_, join(track_word(track), " COMP AUTO", on_off(on)),
                                 UndoScope::of_channel(track));
    if (track >= max_tracks || !engine_.set_track_comp_auto_makeup(track, on)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

bool ViewModel::set_track_comp_param(std::size_t track, engine::CompParam param, float value)
{
    SetHistory::Transaction step(history_, join(track_word(track), " COMP ", comp_word(param)),
                                 UndoScope::of_channel(track),
                                 merge_key("channel.comp", track, static_cast<std::uint64_t>(param)));
    if (track >= max_tracks || !engine_.set_track_comp_param(track, param, value)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

bool ViewModel::set_track_level(std::size_t track, float db)
{
    SetHistory::Transaction step(history_, join(track_word(track), " LEVEL"), UndoScope::of_channel(track),
                                 merge_key("channel.level", track));
    if (track >= max_tracks || !engine_.set_track_level(track, db)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

bool ViewModel::set_track_pan(std::size_t track, float pan)
{
    SetHistory::Transaction step(history_, join(track_word(track), " PAN"), UndoScope::of_channel(track),
                                 merge_key("channel.pan", track));
    if (track >= max_tracks || !engine_.set_track_pan(track, pan)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

bool ViewModel::set_track_vari(std::size_t track, float vari)
{
    SetHistory::Transaction step(history_, join(track_word(track), " VARI"), UndoScope::of_channel(track),
                                 merge_key("channel.vari", track));
    return track < max_tracks && engine_.set_track_vari(track, vari);
}

bool ViewModel::set_track_cue(std::size_t track, bool on)
{
    if (track >= max_tracks || !engine_.set_track_cue(track, on)) {
        return false;
    }
    track_fx_changed(track);
    return true;
}

void ViewModel::clear_track_clip(std::size_t track)
{
    if (track < max_tracks && state_.tracks[track].clip_latched) {
        state_.tracks[track].clip_latched = false;
        pending_dirty_ |= dirty_tracks | dirty_meters;
    }
}

// ---------------------------------------------------------------------------
// The MASTER tab (issue #87)

namespace {

bool same_master_tab(const ViewModel::MasterTabView& a, const ViewModel::MasterTabView& b) noexcept
{
    return a.comp.on == b.comp.on && a.comp.auto_makeup == b.comp.auto_makeup && a.comp.params == b.comp.params &&
           a.comp.makeup_applied_db == b.comp.makeup_applied_db && a.limit.on == b.limit.on &&
           a.limit.true_peak == b.limit.true_peak && a.limit.params == b.limit.params &&
           a.limit.latency_frames == b.limit.latency_frames && a.level_db == b.level_db && a.cue_live == b.cue_live &&
           a.cue_mix == b.cue_mix && a.cue_level_db == b.cue_level_db && a.cue == b.cue &&
           a.track_count == b.track_count && a.sample_rate == b.sample_rate && a.panic_holding == b.panic_holding;
}

} // namespace

std::uint32_t ViewModel::poll_master_tab()
{
    MasterTabView v;
    v.comp = engine_.master_comp();
    v.limit = engine_.master_limit();
    v.level_db = engine_.master_level_db();
    v.cue_live = engine_.cue_live();
    v.cue_mix = engine_.cue_mix();
    v.cue_level_db = engine_.cue_level_db();
    v.track_count = std::min(engine_.track_count(), max_tracks);
    for (std::size_t t = 0; t < v.track_count; ++t) {
        v.cue[t] = engine_.track_cue(t);
    }
    v.sample_rate = engine_.sample_rate() > 0.0 ? engine_.sample_rate() : 48000.0;
    v.panic_holding = engine_.panic_holding();
    if (master_overlay_) {
        master_overlay_(v);
    }
    if (same_master_tab(v, master_tab_)) {
        return dirty_none;
    }
    master_tab_ = v;
    return dirty_master_tab;
}

void ViewModel::master_changed()
{
    pending_dirty_ |= poll_master_tab();
}

// ---------------------------------------------------------------------------
// The MODULATORS tab (issue #120)

bool ModTrace::push(float value, double now_ms) noexcept
{
    if (size_ > 0 && now_ms >= last_ms_ && now_ms - last_ms_ < interval_ms) {
        return false;
    }
    // A clock that went back (a new session in a test) starts the spacing again.
    last_ms_ = size_ > 0 && now_ms >= last_ms_ && now_ms - last_ms_ < 2.0 * interval_ms ? last_ms_ + interval_ms : now_ms;
    ring_[head_] = value != value ? 0.0f : std::clamp(value, 0.0f, 1.0f);
    head_ = (head_ + 1) % capacity;
    size_ = std::min(size_ + 1, capacity);
    ++revision_;
    return true;
}

void ModTrace::clear() noexcept
{
    head_ = 0;
    size_ = 0;
    ++revision_;
}

float ModTrace::at(std::size_t i) const noexcept
{
    if (i >= size_) {
        return 0.0f;
    }
    return ring_[(head_ + capacity - size_ + i) % capacity];
}

std::uint32_t ViewModel::poll_bank()
{
    const auto& bank = engine_.modulation();
    std::array<engine::ModulatorSettings, engine::modulator_count> settings{};
    std::array<std::uint16_t, engine::modulator_count> targets{};
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        settings[m] = bank.modulator(m);
    }
    for (const auto& a : bank.assignments()) {
        if (a.modulator < engine::modulator_count) {
            ++targets[a.modulator];
        }
    }
    bool same = targets == modulators_.targets && bank.assignment_count() == modulators_.assignments;
    for (std::size_t m = 0; same && m < engine::modulator_count; ++m) {
        const auto& a = settings[m];
        const auto& b = modulators_.settings[m];
        same = a.type == b.type && a.on == b.on && a.values == b.values;
    }
    // The assignments themselves (issue #124: the range, SEL).
    const auto list = bank.assignments();
    same = same && list.size() == modulators_.list.size();
    for (std::size_t i = 0; same && i < list.size(); ++i) {
        const auto& a = list[i];
        const auto& b = modulators_.list[i];
        same = a.modulator == b.modulator && a.target == b.target && a.from == b.from && a.to == b.to &&
               a.follow_selected == b.follow_selected;
    }
    // SCENE's per-scene values (issue #259).
    for (std::size_t m = 0; same && m < engine::modulator_count; ++m) {
        const auto values = engine_.modulator_scene_values(m);
        same = std::equal(values.begin(), values.end(), modulators_.scene_values[m].begin(),
                          modulators_.scene_values[m].end());
    }
    if (same) {
        return dirty_none;
    }
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        const auto values = engine_.modulator_scene_values(m);
        modulators_.scene_values[m].assign(values.begin(), values.end());
    }
    modulators_.list.assign(list.begin(), list.end());
    modulators_.settings = settings;
    modulators_.targets = targets;
    modulators_.assignments = bank.assignment_count();
    return dirty_modulators;
}

std::uint32_t ViewModel::poll_modulators(double now_ms)
{
    const std::uint32_t dirty = poll_bank();
    // The readout's outputs (ADR 0147: once per frame; a new snapshot every
    // 4 ms while the device runs). A slot without a type shows nothing.
    const auto& r = engine_.mod_readout();
    auto& v = modulators_;
    v.readout_serial = r.serial;
    v.scene = r.serial > 0 ? r.scene : engine::no_scene; // issue #259: SCENE's current scene
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        const bool typed = v.settings[m].type != engine::ModType::none;
        const auto& o = r.modulators[m];
        v.output[m] = r.serial > 0 && typed ? o.output : 0.0f;
        v.step[m] = r.serial > 0 && typed ? o.step : -1;
        v.sounding[m] = r.serial > 0 && typed && o.sounding;
        v.length[m] = r.serial > 0 && typed ? o.length : -1;
    }
    if (r.serial == 0) {
        v.readouts.clear();
    } else {
        const auto list = r.list();
        v.readouts.assign(list.begin(), list.end()); // issue #124: the target list's values
    }
    if (modulators_overlay_) {
        modulators_overlay_(v, now_ms);
    }
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        if (v.settings[m].type == engine::ModType::none) {
            if (v.traces[m].size() > 0) {
                v.traces[m].clear();
            }
            continue;
        }
        (void)v.traces[m].push(v.output[m], now_ms);
    }
    return dirty;
}

namespace {

// Issue #454: the modulators' undo labels ("M3 LFO RATE", "M3 STEP 05",
// "M3 GATE LOW", "M3 CLEAR") and whether a setting is a choice (its edits
// don't merge).
std::string upper(std::string_view s)
{
    std::string out(s);
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return out;
}

std::string mod_label(std::size_t modulator, const engine::ModulatorSettings& s)
{
    std::string label = mod_slot_name(modulator);
    if (const std::string_view type = mod_type_name(s.type); !type.empty()) {
        label += ' ';
        label += type;
    }
    return label;
}

// The editor control that writes `setting` of `s` (ModCtl::count: none).
ModCtl mod_setting_ctl(const engine::ModulatorSettings& s, std::size_t setting) noexcept
{
    for (std::size_t i = 0; i < mod_ctl_count; ++i) {
        const auto ctl = static_cast<ModCtl>(i);
        if (mod_ctl_fits(ctl, s.type) && mod_ctl_setting(ctl, s) == setting) {
            return ctl;
        }
    }
    return ModCtl::count;
}

// A STEP's step value index, or -1.
int mod_step_index(const engine::ModulatorSettings& s, std::size_t setting) noexcept
{
    const auto first = static_cast<std::size_t>(engine::StepSetting::value_0);
    if (s.type != engine::ModType::step || setting < first || setting >= first + 16) {
        return -1;
    }
    return static_cast<int>(setting - first);
}

std::string mod_setting_label(std::size_t modulator, const engine::ModulatorSettings& s, std::size_t setting)
{
    std::string label = mod_label(modulator, s);
    if (const int step = mod_step_index(s, setting); step >= 0) {
        const int n = step + 1;
        return label + (n < 10 ? " STEP 0" : " STEP ") + std::to_string(n);
    }
    const ModCtl ctl = mod_setting_ctl(s, setting);
    if (ctl == ModCtl::count) {
        return label;
    }
    if (mod_ctl_is_gate(ctl)) {
        label += " GATE";
    }
    return label + ' ' + upper(mod_ctl_label(ctl));
}

// A merge key for a setting: a knob's drag, a run of - / + or a CC sweep is
// one step (a STEP's values, painted across the grid, are one target);
// choices never merge.
std::uint64_t mod_setting_key(std::size_t modulator, const engine::ModulatorSettings& s, std::size_t setting) noexcept
{
    if (mod_step_index(s, setting) >= 0) {
        return merge_key("mod.steps", modulator);
    }
    const ModCtl ctl = mod_setting_ctl(s, setting);
    if (ctl != ModCtl::count && mod_ctl_is_choice(ctl)) {
        return 0;
    }
    return merge_key("mod.setting", modulator, setting);
}

std::uint64_t mod_target_key(std::size_t modulator, const engine::ModAddress& target, bool follow_selected) noexcept
{
    const std::uint64_t address = (std::uint64_t{static_cast<std::uint8_t>(target.domain)} << 24) |
                                  (std::uint64_t{target.track} << 16) | (std::uint64_t{target.slot} << 8) |
                                  std::uint64_t{target.param};
    return merge_key("mod.target", modulator, address, follow_selected ? 1u : 0u);
}

} // namespace

bool ViewModel::set_modulator(std::size_t modulator, const engine::ModulatorSettings& settings)
{
    // A new type, ON / OFF or a whole modulator: one step, never merged.
    std::optional<SetHistory::Transaction> step;
    if (modulator < engine::modulator_count) {
        const engine::ModulatorSettings& have = engine_.modulation().modulator(modulator);
        std::string label = settings.type == engine::ModType::none ? mod_slot_name(modulator) + " CLEAR"
                                                                   : mod_label(modulator, settings);
        if (have.type == settings.type && have.type != engine::ModType::none && have.on != settings.on) {
            label += settings.on ? " ON" : " OFF";
        }
        step.emplace(history_, std::move(label), UndoScope::of_modulators());
    }
    if (modulator >= engine::modulator_count || engine_.set_modulator(modulator, settings) != engine::ModResult::ok) {
        return false;
    }
    pending_dirty_ |= poll_bank();
    return true;
}

bool ViewModel::set_modulator_on(std::size_t modulator, bool on)
{
    if (modulator >= engine::modulator_count) {
        return false;
    }
    auto s = engine_.modulation().modulator(modulator);
    if (s.type == engine::ModType::none) {
        return false;
    }
    s.on = on;
    return set_modulator(modulator, s);
}

bool ViewModel::set_modulator_setting(std::size_t modulator, std::size_t setting, float value)
{
    // ADR 0477 item 6: a MACRO's value is played live, not a step.
    std::optional<SetHistory::NotAStep> live;
    std::optional<SetHistory::Transaction> step; // issue #454: every other setting is a step
    if (modulator < engine::modulator_count) {
        const engine::ModulatorSettings& s = engine_.modulation().modulator(modulator);
        if (s.type == engine::ModType::macro && setting == static_cast<std::size_t>(engine::MacroSetting::value)) {
            live.emplace(history_);
        } else {
            step.emplace(history_, mod_setting_label(modulator, s, setting), UndoScope::of_modulators(),
                         mod_setting_key(modulator, s, setting));
        }
    }
    if (modulator >= engine::modulator_count ||
        engine_.set_modulator_setting(modulator, setting, value) != engine::ModResult::ok) {
        return false;
    }
    pending_dirty_ |= poll_bank();
    return true;
}

bool ViewModel::assign_modulation(const engine::ModAssignment& assignment)
{
    // ASSIGN, a span dragged, FROM / TO: one target's drag is one step (its
    // removal at a span of 0 and back included).
    SetHistory::Transaction step(history_, join(mod_slot_name(assignment.modulator), " ASSIGN"),
                                 UndoScope::of_modulators(),
                                 mod_target_key(assignment.modulator, assignment.target, assignment.follow_selected));
    if (engine_.assign_modulation(assignment) != engine::ModResult::ok) {
        return false;
    }
    pending_dirty_ |= poll_bank();
    return true;
}

bool ViewModel::remove_modulation(std::size_t modulator, const engine::ModAddress& target, bool follow_selected)
{
    SetHistory::Transaction step(history_, join(mod_slot_name(modulator), " UNASSIGN"), UndoScope::of_modulators(),
                                 mod_target_key(modulator, target, follow_selected));
    if (engine_.remove_modulation(modulator, target, follow_selected) != engine::ModResult::ok) {
        return false;
    }
    pending_dirty_ |= poll_bank();
    return true;
}

bool ViewModel::clear_modulator(std::size_t modulator)
{
    SetHistory::Transaction step(history_, join(mod_slot_name(modulator), " CLEAR"), UndoScope::of_modulators());
    if (modulator >= engine::modulator_count || engine_.clear_modulator(modulator) != engine::ModResult::ok) {
        return false;
    }
    pending_dirty_ |= poll_bank();
    return true;
}

bool ViewModel::set_modulator_scene_value(std::size_t modulator, engine::SceneId scene, float value)
{
    SetHistory::Transaction step(history_, join(mod_slot_name(modulator), " SCENE VALUE"), UndoScope::of_modulators(),
                                 merge_key("mod.scene", modulator, scene));
    if (engine_.set_modulator_scene_value(modulator, scene, value) != engine::ModResult::ok) {
        return false;
    }
    pending_dirty_ |= poll_bank();
    return true;
}

bool ViewModel::unset_modulator_scene_value(std::size_t modulator, engine::SceneId scene)
{
    SetHistory::Transaction step(history_, join(mod_slot_name(modulator), " SCENE UNSET"), UndoScope::of_modulators());
    if (engine_.unset_modulator_scene_value(modulator, scene) != engine::ModResult::ok) {
        return false;
    }
    pending_dirty_ |= poll_bank();
    return true;
}

bool ViewModel::set_master_comp_on(bool on)
{
    SetHistory::Transaction step(history_, join("MASTER COMP", on_off(on)), UndoScope::of_master());
    engine_.set_master_comp_on(on);
    master_changed();
    return true;
}

bool ViewModel::set_master_comp_auto(bool on)
{
    SetHistory::Transaction step(history_, join("MASTER COMP AUTO", on_off(on)), UndoScope::of_master());
    engine_.set_master_comp_auto_makeup(on);
    master_changed();
    return true;
}

bool ViewModel::set_master_comp_param(engine::CompParam param, float value)
{
    SetHistory::Transaction step(history_, join("MASTER COMP ", comp_word(param)), UndoScope::of_master(),
                                 merge_key("master.comp", static_cast<std::uint64_t>(param)));
    const bool ok = engine_.set_master_comp_param(param, value);
    master_changed();
    return ok;
}

bool ViewModel::set_master_limit_on(bool on)
{
    SetHistory::Transaction step(history_, join("MASTER LIMIT", on_off(on)), UndoScope::of_master());
    engine_.set_master_limit_on(on);
    master_changed();
    return true;
}

bool ViewModel::set_master_limit_true_peak(bool on)
{
    SetHistory::Transaction step(history_, join("MASTER LIMIT TRUE PEAK", on_off(on)), UndoScope::of_master());
    engine_.set_master_limit_true_peak(on);
    master_changed();
    return true;
}

bool ViewModel::set_master_limit_param(engine::LimitParam param, float value)
{
    SetHistory::Transaction step(history_, join("MASTER LIMIT ", limit_word(param)), UndoScope::of_master(),
                                 merge_key("master.limit", static_cast<std::uint64_t>(param)));
    const bool ok = engine_.set_master_limit_param(param, value);
    master_changed();
    return ok;
}

bool ViewModel::set_master_level(float db)
{
    SetHistory::Transaction step(history_, "MASTER LEVEL", UndoScope::of_master(), merge_key("master.level"));
    const bool ok = engine_.set_master_level_db(db);
    master_changed();
    return ok;
}

bool ViewModel::set_cue_mix(float main_share)
{
    const bool ok = engine_.set_cue_mix(main_share);
    master_changed();
    return ok;
}

bool ViewModel::set_cue_level(float db)
{
    const bool ok = engine_.set_cue_level_db(db);
    master_changed();
    return ok;
}

void ViewModel::cue_all_to_main()
{
    const auto count = std::min(engine_.track_count(), max_tracks);
    for (std::size_t t = 0; t < count; ++t) {
        if (engine_.track_cue(t)) {
            (void)set_track_cue(t, false);
        }
    }
    master_changed();
}

void ViewModel::report_outputs(int device_outputs, int cue_pair)
{
    report_outputs(OutputsView{device_outputs, cue_pair});
}

void ViewModel::report_outputs(const OutputsView& outputs)
{
    if (!(outputs == state_.outputs)) {
        state_.outputs = outputs;
        pending_dirty_ |= dirty_master_tab | dirty_track_fx;
    }
}

// ---------------------------------------------------------------------------
// The CLIP BAR (issue #85)

namespace {

constexpr double usage_poll_ms = 250.0;
constexpr double heard_poll_ms = 100.0;
constexpr double launch_wait_ms = 2000.0; // a launch the audio thread never took (no device): stop waiting

bool same_track_clip(const engine::TrackClip& a, const engine::TrackClip& b) noexcept
{
    return a.playing == b.playing && a.pending == b.pending && a.origin_beat == b.origin_beat &&
           a.repoints == b.repoints && a.scene == b.scene && a.pending_scene == b.pending_scene;
}

bool same_usage(const engine::ClipUsage& a, const engine::ClipUsage& b)
{
    return a.tracks == b.tracks && a.scenes == b.scenes && a.linked == b.linked;
}

} // namespace

std::uint32_t ViewModel::poll_clip_bar(double now_ms, bool force)
{
    ClipBarView& v = clip_bar_;
    const std::size_t sel = state_.selected;
    std::uint32_t dirty = dirty_none;
    const bool track_changed = sel != v.track;
    if (track_changed) {
        v.track = sel;
        force = true;
    }
    if (sel >= engine_.track_count()) {
        if (v.clip != engine::no_clip || v.shown) {
            v = ClipBarView{};
            v.track = sel;
            dirty |= dirty_clip_bar;
        }
        return dirty;
    }
    engine::TrackClip on_track = engine_.current_track_clip(sel);
    if (clip_bar_overlay_) {
        clip_bar_overlay_(&on_track, nullptr);
    }
    if (!same_track_clip(on_track, v.on_track)) {
        v.on_track = on_track;
        dirty |= dirty_clip_bar;
        force = true; // its uses may have moved with it
    }
    engine::ClipId want = on_track.current();
    // A launch sent but not yet taken: it is the track's clip already.
    if (launched_clip_ != engine::no_clip) {
        if (launched_track_ != sel || want == launched_clip_ || now_ms - launched_ms_ >= launch_wait_ms ||
            !engine_.clip_store().get(launched_clip_)) {
            launched_clip_ = engine::no_clip;
        } else {
            want = launched_clip_;
        }
    }
    // A track with no clip shows none (ADR 0359): nothing comes over from
    // the track selected before. A clip stopped here stays shown while the
    // track stays selected, to launch again with a tap (as built, ADR 0360).
    if (want == engine::no_clip && !track_changed) {
        want = v.clip;
    }
    std::shared_ptr<const engine::Clip> shown = engine_.clip_store().get(want);
    if (!shown) {
        want = engine::no_clip;
    }
    const bool clip_changed = want != v.clip || shown != v.shown;
    if (clip_changed) {
        v.clip = want;
        v.shown = std::move(shown);
        dirty |= dirty_clip_bar;
        force = true;
    }
    // Issue #459: the undo line names the set's next UNDO.
    const std::string_view undo_label = history_.undo_label();
    const bool locked = want != engine::no_clip && engine_.clip_recording(want);
    const engine::RecStatus rec = engine_.rec_status(sel);
    if (undo_label != v.undo_label || locked != v.locked || rec.phase != v.rec.phase || rec.pass != v.rec.pass) {
        v.undo_label = std::string(undo_label);
        v.locked = locked;
        v.rec = rec;
        dirty |= dirty_clip_bar;
    }
    if (force || usage_poll_ms_ < 0.0 || now_ms - usage_poll_ms_ >= usage_poll_ms) {
        usage_poll_ms_ = now_ms;
        engine::ClipUsage usage = want != engine::no_clip ? engine_.clip_usage(want) : engine::ClipUsage{};
        if (clip_bar_overlay_) {
            clip_bar_overlay_(nullptr, &usage);
        }
        if (!same_usage(usage, v.usage)) {
            v.usage = std::move(usage);
            dirty |= dirty_clip_bar;
        }
    }
    if (force || heard_poll_ms_ < 0.0 || now_ms - heard_poll_ms_ >= heard_poll_ms) {
        heard_poll_ms_ = now_ms;
        // What + ADD LAST would add now (0068): its window and placement.
        const engine::Clip* clip = v.shown.get();
        // As Engine::add_last: a new clip is 2 bars of the set's meter (ADR 0323).
        const std::uint32_t beats =
            clip != nullptr ? clip->beats() : engine::clip_beats_for_bars(2, engine_.set_meter());
        const engine::StepLength step = clip != nullptr ? clip->step() : engine::StepLength::sixteenth;
        const bool playing = clip != nullptr && on_track.playing == clip->id();
        const engine::AddLastWindow window =
            engine::add_last_window(engine_.grid_beat_position(), beats, playing, on_track.origin_beat,
                                    engine_.beats_per_bar(), static_cast<double>(engine_.meter_beat()));
        const double half_step =
            static_cast<double>(engine::ticks_per_step(step)) / (2.0 * static_cast<double>(engine::ticks_per_beat));
        const std::vector<engine::PlayedNote> played =
            engine_.notes_played(sel, window.from_beat - half_step, window.to_beat);
        std::vector<engine::ClipNote> heard;
        if (!played.empty()) {
            heard = engine::place_played_notes(played, window, beats * engine::ticks_per_beat, step);
            if (clip != nullptr) {
                const auto notes = clip->notes();
                std::erase_if(heard, [&](const engine::ClipNote& n) {
                    return std::any_of(notes.begin(), notes.end(), [&](const engine::ClipNote& c) {
                        return c.pitch == n.pitch && c.start == n.start;
                    });
                });
            }
        }
        if (heard != v.heard) {
            v.heard = std::move(heard);
            dirty |= dirty_clip_bar;
        }
    }
    return dirty;
}

void ViewModel::after_clip_edit(const engine::ClipEditResult& r)
{
    // The bar follows the clip the gesture landed in (a copy, or the
    // original an undo went back to, 0075).
    if (r.clip != engine::no_clip && r.clip != clip_bar_.clip && engine_.clip_store().get(r.clip)) {
        clip_bar_.clip = r.clip;
    }
    pending_dirty_ |= dirty_clip_bar;
    (void)poll_clip_bar(last_ms_ < 0.0 ? 0.0 : last_ms_, true);
}

void ViewModel::launched(engine::ClipId clip, double now_ms)
{
    launched_track_ = state_.selected;
    launched_clip_ = clip;
    launched_ms_ = now_ms;
    clip_bar_.clip = clip;
    pending_dirty_ |= dirty_clip_bar;
    (void)poll_clip_bar(now_ms, true);
}

std::string ViewModel::clip_step_label(std::string_view what, engine::ClipId clip) const
{
    std::string s(what.empty() ? std::string_view("EDIT") : what);
    if (const auto c = engine_.clip_store().get(clip)) {
        s += ' ';
        s += c->name();
    }
    return s;
}

std::uint64_t ViewModel::clip_gesture_key(bool continues_gesture) noexcept
{
    if (!continues_gesture) {
        ++clip_gesture_; // a new gesture: a step of its own
    }
    return merge_key("clip.gesture", clip_gesture_);
}

void ViewModel::pass_landed(const engine::RecordResult& pass)
{
    // Issue #459 (ADR 0477 item 5): a ● REC pass that changed its clip is one
    // step when it lands: its clip before the pass (none: REC made it, or
    // it recorded into a copy of a shared clip that the track held before)
    // and after it.
    if (!pass.changed || pass.clip == engine::no_clip || pass.previous == nullptr) {
        return;
    }
    SetParts after = history_.capture_now(UndoScope::of_clips());
    if (!after.clips) {
        return;
    }
    SetParts before = after;
    auto& clips = before.clips->clips;
    const auto at = std::ranges::find(clips, pass.clip, &engine::ClipsPartClip::id);
    if (at == clips.end()) {
        return;
    }
    if (pass.created || pass.copied_from != engine::no_clip) {
        *at = engine::ClipsPartClip{pass.clip, nullptr, {}};
    } else {
        at->clip = pass.previous;
    }
    if (pass.copied_from != engine::no_clip && pass.track < before.clips->tracks.size()) {
        auto& held = before.clips->tracks[pass.track];
        for (engine::ClipId* c : {&held.playing, &held.pending}) {
            if (*c == pass.clip) {
                *c = pass.copied_from;
            }
        }
    }
    const char* mode = pass.mode == engine::RecordMode::replace ? "REC REPL" : "REC ODUB";
    history_.add_step(clip_step_label(mode, pass.clip), UndoScope::of_clips(),
                      std::move(before), std::move(after));
}

engine::ClipEditResult ViewModel::edit_clip(const engine::ClipEdit& edit, bool continues_gesture, std::string_view what)
{
    if (clip_bar_.clip == engine::no_clip) {
        return {};
    }
    // Issue #459: a step of the set's UNDO; a gesture's edits are one.
    SetHistory::Transaction step(history_, clip_step_label(what, clip_bar_.clip), UndoScope::of_clips(),
                                 clip_gesture_key(continues_gesture));
    auto r = engine_.edit_clip(clip_bar_.clip, edit, continues_gesture, state_.selected);
    after_clip_edit(r);
    return r;
}

engine::ClipEditResult ViewModel::edit_clip_contents(engine::ClipContents contents, bool continues_gesture,
                                                     std::string_view what)
{
    if (clip_bar_.clip == engine::no_clip) {
        return {};
    }
    SetHistory::Transaction step(history_, clip_step_label(what, clip_bar_.clip), UndoScope::of_clips(),
                                 clip_gesture_key(continues_gesture));
    auto r = engine_.edit_clip_contents(clip_bar_.clip, std::move(contents), continues_gesture, state_.selected);
    after_clip_edit(r);
    return r;
}

engine::ClipEditResult ViewModel::set_clip_text(std::size_t track, engine::ClipId clip, std::string text,
                                                bool continues_gesture)
{
    const auto now = engine_.clip_store().get(clip);
    if (!now) {
        return {};
    }
    auto contents = now->contents();
    contents.text = std::move(text);
    // Issue #459: a step of the set's UNDO; a visit's typing is one, however
    // long its pauses (kept open until another step, an undo or a redo).
    const std::uint64_t key = clip_gesture_key(continues_gesture);
    engine::ClipEditResult r;
    {
        SetHistory::Transaction step(history_, clip_step_label("TEXT", clip), UndoScope::of_clips(), key);
        r = engine_.edit_clip_contents(clip, std::move(contents), continues_gesture, track);
    }
    history_.keep_open(key);
    if (track == state_.selected && clip == clip_bar_.clip) {
        after_clip_edit(r);
    } else {
        pending_dirty_ |= dirty_clip_bar;
    }
    return r;
}

engine::PrintFxResult ViewModel::print_midi_fx()
{
    if (clip_bar_.clip == engine::no_clip) {
        return {};
    }
    const std::size_t sel = state_.selected;
    // Issue #459: a step of the set's UNDO (the MIDI FX it switches OFF come
    // back ON with the original), the clips and the track's channel (#452).
    UndoScope scope = UndoScope::of_clips();
    scope |= UndoScope::of_channel(sel);
    scope |= UndoScope::of_scenes(); // the scene slot it repoints (issue #460)
    SetHistory::Transaction step(history_, clip_step_label("PRINT FX", clip_bar_.clip), scope);
    auto r = engine_.print_midi_fx(sel, clip_bar_.clip);
    if (r) {
        clip_bar_.clip = r.printed;
        midi_fx_changed(sel);
        pending_dirty_ |= dirty_clip_bar;
        (void)poll_clip_bar(last_ms_ < 0.0 ? 0.0 : last_ms_, true);
    }
    return r;
}

engine::AddLastResult ViewModel::add_last()
{
    const std::size_t sel = state_.selected;
    engine::AddLastOptions options;
    options.new_bars = engine_.add_last_bars(); // the set's (issue #372)
    // Issue #459: one step, the clip it made included (its launch isn't).
    SetHistory::Transaction step(history_, track_undo_label("+ ADD LAST", sel), UndoScope::of_clips());
    engine::AddLastResult r = engine_.add_last(sel, options);
    if (r.clip == engine::no_clip) {
        return r;
    }
    if (r.created) {
        if (engine_.launch_clip(sel, r.clip)) {
            launched(r.clip, last_ms_ < 0.0 ? 0.0 : last_ms_);
        }
    } else {
        clip_bar_.clip = r.clip;
        pending_dirty_ |= dirty_clip_bar;
        (void)poll_clip_bar(last_ms_ < 0.0 ? 0.0 : last_ms_, true);
    }
    return r;
}

bool ViewModel::press_rec(const engine::RecordOptions& options)
{
    // Issue #459: arming is played live; the clip it makes (or the copy of a
    // shared one) is part of the pass's step when it lands (pass_landed).
    SetHistory::NotAStep live(history_);
    const bool ok = engine_.press_rec(state_.selected, options);
    pending_dirty_ |= dirty_clip_bar;
    return ok;
}

bool ViewModel::launch_clip()
{
    if (clip_bar_.clip == engine::no_clip || !engine_.launch_clip(state_.selected, clip_bar_.clip)) {
        return false;
    }
    launched(clip_bar_.clip, last_ms_ < 0.0 ? 0.0 : last_ms_);
    return true;
}

bool ViewModel::stop_clip()
{
    return engine_.launch_stop(state_.selected);
}

engine::ClipId ViewModel::new_clip()
{
    engine::ClipContents contents;
    contents.beats = engine::clip_beats_for_bars(1, engine_.set_meter()); // a bar of the set's meter (ADR 0323)
    contents.step = engine::StepLength::sixteenth;
    return add_clip(std::move(contents), "NEW CLIP");
}

engine::ClipId ViewModel::add_clip(engine::ClipContents contents, std::string label)
{
    const std::size_t sel = state_.selected;
    if (sel >= engine_.track_count()) {
        return engine::no_clip;
    }
    // Issue #459: one step (its launch isn't one).
    if (label.empty()) {
        label = contents.name.empty() ? std::string("RECENT CLIP") : "RECENT " + contents.name;
    }
    SetHistory::Transaction step(history_, label, UndoScope::of_clips());
    const engine::ClipId id = engine_.clip_store().create(std::move(contents));
    if (id == engine::no_clip) {
        return id;
    }
    if (!engine_.launch_clip(sel, id)) {
        (void)engine_.clip_store().remove(id);
        return engine::no_clip;
    }
    launched(id, last_ms_ < 0.0 ? 0.0 : last_ms_);
    return id;
}

engine::ClipId ViewModel::add_clip_as_edit(engine::ClipContents contents, std::string label)
{
    // Issue #459: the clip and its notes, one step.
    SetHistory::Transaction step(history_, label, UndoScope::of_clips());
    engine::ClipContents empty;
    empty.name = contents.name;
    empty.beats = contents.beats;
    empty.step = contents.step;
    empty.quantize = contents.quantize;
    const engine::ClipId id = add_clip(std::move(empty), std::move(label));
    if (id == engine::no_clip) {
        return id;
    }
    // The name the store gave it (CLIP_012), unless `contents` has one.
    if (const auto made = engine_.clip_store().get(id); made && contents.name.empty()) {
        contents.name = made->name();
    }
    // A new clip, used only here: edited in place (no copy).
    after_clip_edit(engine_.edit_clip_contents(id, std::move(contents)));
    return id;
}

bool ViewModel::launch_clip_on(std::size_t track, engine::ClipId clip)
{
    if (track >= engine_.track_count() || !engine_.clip_store().get(clip)) {
        return false;
    }
    pending_dirty_ |= dirty_clip_bar;
    return engine_.launch_clip(track, clip);
}

std::shared_ptr<const engine::Clip> ViewModel::clip(engine::ClipId id) const
{
    return engine_.clip_store().get(id);
}

bool ViewModel::set_clip_linked(bool linked)
{
    // Issue #459: SHARE is a step of the set's UNDO.
    SetHistory::Transaction step(history_, clip_step_label(linked ? "SHARE LINKED" : "SHARE COPY", clip_bar_.clip),
                                 UndoScope::of_clips());
    if (clip_bar_.clip == engine::no_clip || !engine_.set_clip_linked(clip_bar_.clip, linked)) {
        return false;
    }
    clip_bar_.usage.linked = linked; // shown at once; the poll confirms it
    pending_dirty_ |= dirty_clip_bar;
    return true;
}

} // namespace pun::ui
