// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The view model's state (issue #76): plain structs the screens read, folded
// from the engine's events and a few polled values. No JUCE, no engine
// object: fold_event() is a pure function of the state and one event, so
// it is unit tested. It grows with the blocks; for now it covers what the
// first blocks need (meters, clips and launches, REC and STOP, transport
// and grid, key, CPU, MAIN, scenes).

#include <pun/engine/clip.hpp>
#include <pun/engine/event.hpp>
#include <pun/engine/oscillator.hpp>
#include <pun/engine/track.hpp>
#include <pun/ui/cpu_monitor.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pun::ui {

inline constexpr std::size_t max_tracks = 16; // ADR 0052: up to 16 tracks

// Issue #290 (ADR 0332): a track's one MUTE/SOLO button. Each press goes to
// the next state, OFF -> MUTE -> SOLO -> OFF; the engine keeps its mute and
// solo, which the button sets as one (MUTE: mute on, solo off; SOLO: solo
// on, mute off; OFF: both off). Both on (an old set, MUTE n then SOLO n)
// shows MUTE, and its next press goes to SOLO.
enum class MuteSolo : std::uint8_t { off, mute, solo };

[[nodiscard]] constexpr MuteSolo mute_solo_of(bool mute, bool solo) noexcept
{
    return mute ? MuteSolo::mute : solo ? MuteSolo::solo : MuteSolo::off;
}
[[nodiscard]] constexpr MuteSolo next_mute_solo(MuteSolo s) noexcept
{
    switch (s) {
    case MuteSolo::off: return MuteSolo::mute;
    case MuteSolo::mute: return MuteSolo::solo;
    case MuteSolo::solo: return MuteSolo::off;
    }
    return MuteSolo::off;
}
// "OFF", "MUTE", "SOLO": the edit strip's and TRACK FX's button.
[[nodiscard]] constexpr const char* mute_solo_text(MuteSolo s) noexcept
{
    return s == MuteSolo::mute ? "MUTE" : s == MuteSolo::solo ? "SOLO" : "OFF";
}

// Issue #84: an arpeggiator's steps in one MIDI FX slot, from its
// midi_fx_step events (ADR 0096): the step playing and the pattern's length,
// and the pitch seen at each step index so far (the step strip), cleared
// when the pattern's length changes.
struct MidiFxStepView {
    static constexpr std::size_t pattern_capacity = 32;
    std::uint16_t step = 0;
    std::uint16_t steps = 0;
    std::uint8_t pitch = 0;
    bool playing = false;
    std::array<std::uint8_t, pattern_capacity> pattern{}; // pitch + 1 at a step index (0: not seen)
    friend bool operator==(const MidiFxStepView&, const MidiFxStepView&) = default;
};

struct TrackView {
    std::array<float, 2> out_peak{};    // channel output (after Level / Pan / MUTE), decaying display level
    std::array<float, 2> source_peak{}; // the live source's level, decaying
    float comp_gr_db = 0.0f;            // the track compressor's gain reduction
    // The clip (0065): what plays, its step, and a pending launch or stop.
    std::uint32_t clip = 0;             // ClipId playing (0: none)
    bool clip_playing = false;
    std::uint16_t step = 0;
    std::uint16_t steps = 0;
    std::uint8_t sounding = 0;          // clip notes sounding now
    // Issue #85: the clip notes sounding now, by pitch (clip_note events; a
    // stopped clip clears them): the CLIP BAR inverts their cells.
    std::array<std::uint64_t, 2> clip_pitches{};
    [[nodiscard]] bool clip_pitch_on(std::uint8_t pitch) const noexcept
    {
        return ((clip_pitches[pitch / 64] >> (pitch % 64)) & 1u) != 0;
    }
    bool launch_pending = false;
    bool stop_pending = false;
    std::uint32_t pending_clip = 0;
    // ● REC (0056) and STOP (0021).
    bool rec_armed = false;
    bool rec_stopping = false;          // armed to stop at the bar line
    bool recording = false;
    std::uint32_t rec_beats_left = 0;
    bool take_armed = false;
    std::uint32_t take_beats_left = 0;
    std::uint32_t take_bars = 0;
    // Issue #102: the sound the last KEEP press was for (0 A, 1 B; set by
    // ViewModel::press_keep): SHAPE lights KEEP A or KEEP B while armed.
    std::uint8_t take_keep_into = 0;
    std::uint32_t takes_kept = 0;       // counts kept takes (a sound loaded)
    // Issue #98 (ADR 0121): a REC take running since take_rec_start (engine
    // sample time), into A or B; whether the last one was stopped by the take
    // limit; the last kept take's length in frames (a REC take's bars are 0).
    bool take_recording = false;
    std::int64_t take_rec_start = 0;
    std::uint8_t take_rec_into = 0;
    bool take_rec_capped = false;
    std::uint32_t takes_capped = 0;     // REC takes the limit stopped, so far
    std::uint32_t last_take_frames = 0;
    // Issue #102 (ADR 0127): the last kept take came over a sound the track
    // already had (REC / KEEP A or B from SHAPE): SHAPE stays, no ANALYZING...
    bool last_take_over_sound = false;
    // Issue #295 (ADR 0337): the CHANNELS the last kept take was set to
    // (the take event's: 0 STEREO; 1 L, 2 R when one side was silent).
    std::uint8_t last_take_channels = 0;
    // The key of sound A (0025).
    std::uint8_t root_note = 60;
    engine::RootOrigin root_origin = engine::RootOrigin::given;
    bool key_analyzing = false;
    bool key_detected = false;
    // Polled (not an event): the track has a sound playing.
    bool has_sound = false;
    // Issue #169 (ADR 0191): sound A's wave when it is an oscillator (none:
    // a sample, or no sound); polled with has_sound, set at once by the view
    // model's publishes. An oscillator has no root: the TRACKS cell names
    // the wave.
    engine::OscWave osc_wave = engine::OscWave::none;
    // Issue #199 (ADR 0223): sound A is a KEYMAP (polled and set as
    // osc_wave): a root per zone, so the TRACKS cell says KEYMAP.
    bool keymap = false;
    // Issue #353: sound A is SPEECH (polled and set as osc_wave).
    bool speech = false;
    // Issue #80 (the TRACKS row): polled four times a second, and set at
    // once by the view model's own commands. MUTE (the channel's), the
    // source and its monitor switch.
    bool mute = false;
    bool solo = false; // SOLO (issue #177, ADR 0203), polled and set at once like MUTE
    engine::TrackSource source;
    bool monitor = false;
    // The last take could not be copied (TakeResult::lost): the cell's red
    // error, until STOP is armed again or a take is kept.
    bool take_lost = false;
    // Issue #81 (SOUND IN): NOTHING TO KEEP results so far; key events of
    // sound A so far, and their count when the last take was kept (its
    // ANALYZING... ends at the first one after it that is not analysing);
    // the sound's cents above the root; the last kept take's bars.
    std::uint32_t takes_nothing = 0;
    std::uint32_t key_events = 0;
    std::uint32_t key_events_at_take = 0;
    float root_cents = 0.0f;
    std::uint32_t last_take_bars = 0;
    // Issue #84: the steps of the arps in its MIDI FX slots.
    std::array<MidiFxStepView, 4> fx_steps{};
    // Issue #86 (TRACK FX): each FX slot's output peak (decaying, like
    // out_peak); CLIP latched when the channel's output went over 0 dBFS,
    // until tapped (0060); the channel's peak of each of the last 8 grid bars
    // (bar_peaks[7] is the bar running now, `peak_bar`).
    std::array<std::array<float, 2>, 8> fx_peak{}; // every engine slot (issue #219, ADR 0251)
    // Issue #257 (ADR 0300, 0301): a COMP slot's gain reduction in dB (the
    // meter window's largest, as the channel COMP's comp_gr_db), by slot;
    // 0 when it stops reducing, is OFF or leaves the slot.
    std::array<float, 8> fx_gr_db{};
    // Issue #336 (ADR 0383): the reduction at the window's end, and a GATE
    // slot's light then: open (attacking, open or holding).
    std::array<float, 8> fx_gr_now_db{};
    std::array<bool, 8> fx_gate_open{};
    bool clip_latched = false;
    std::array<float, 8> bar_peaks{};
    std::uint32_t peak_bar = 0;
};

// Issue #357: one of the grid's bar lines, at its engine sample time (-1:
// none), and the beats of the bar from it.
struct GridBarLine {
    std::uint32_t bar = 0;
    std::uint32_t beats = 4;
    std::int64_t at = -1;
};

struct TransportView {
    bool playing = false;
    bool armed = false;               // PLAY pressed, waiting for the bar line
    double tempo_bpm = 120.0;
    std::uint32_t beats_per_bar = 4;
    std::uint32_t bar = 0;            // the grid's last beat event (0-based)
    std::uint32_t beat = 0;
    double song_beats = 0.0;          // transport position in beats (playhead events)
    float grid_tempo_bpm = 120.0f;    // the grid's tempo from its last beat (beat events)
    // A tempo per scene (issue #340, ADR 0370, 0394), polled: the tempo the
    // song is going to (`tempo_bpm` is the tempo now, moving on every beat of
    // a scene's RAMP), and the set's own: the last one set by hand, what a
    // save keeps. A launched scene's TEMPO changes only the first.
    double song_tempo_bpm = 120.0;
    double own_tempo_bpm = 120.0;
    // The meter (ADR 0323): the set's, as asked for (Engine::set_meter; shown
    // at once, what lengths in bars read in), while `beats_per_bar` is the
    // bar in progress's. They differ until the grid's next bar line.
    std::uint32_t set_beats_per_bar = 4;
    // The song position's meter anchor (ADR 0323), in song (transport) beats
    // and bars: where the song's meter started (0 at PLAY), and its meter.
    // A new meter landing while it plays moves it to that bar line; STOP
    // holds it with the position.
    double song_meter_beat = 0.0;
    std::uint32_t song_meter_bar = 0;
    std::uint32_t song_beats_per_bar = 4;
    // The set's launch quantize (ADR 0404, issue #371), polled: BAR, BEAT or
    // NOW (Engine::launch_quantize; never project). The top bar's Q tile.
    engine::LaunchQuantize launch_quantize = engine::LaunchQuantize::bar;
    // Issue #357: the last bar lines (beat events), by bar number.
    std::array<GridBarLine, 16> bar_lines{};
    [[nodiscard]] const GridBarLine* bar_line(std::uint32_t grid_bar) const noexcept
    {
        const auto& l = bar_lines[grid_bar % bar_lines.size()];
        return l.at >= 0 && l.bar == grid_bar ? &l : nullptr;
    }

    // 0061, 0070: a new tempo shows at once and goes solid on the grid's next
    // beat ("ON NEXT BEAT" until then).
    [[nodiscard]] bool tempo_pending() const noexcept
    {
        const double d = tempo_bpm - static_cast<double>(grid_tempo_bpm);
        return d > 0.005 || d < -0.005;
    }
    // Issue #340: a scene's RAMP is moving the tempo; a scene's TEMPO plays
    // (or moves), not the set's own.
    [[nodiscard]] bool tempo_ramping() const noexcept
    {
        const double d = song_tempo_bpm - tempo_bpm;
        return !tempo_pending() && (d > 0.005 || d < -0.005);
    }
    [[nodiscard]] bool tempo_from_scene() const noexcept
    {
        const double d = own_tempo_bpm - tempo_bpm;
        return !tempo_pending() && (tempo_ramping() || d > 0.005 || d < -0.005);
    }
    // ADR 0323: a new meter waits for the grid's next bar line ("→3/4").
    [[nodiscard]] bool meter_pending() const noexcept { return set_beats_per_bar != beats_per_bar; }
};

// A grid beat's key, bar × 4 + beat (ADR 0323): it moves on at every beat
// and never repeats or goes back across a meter change (a bar of 3/4 skips a
// key). A bar is grid_beat_key_bar keys in either meter.
inline constexpr std::uint32_t grid_beat_key_bar = 4;
[[nodiscard]] constexpr std::uint64_t grid_beat_key(const TransportView& t) noexcept
{
    return static_cast<std::uint64_t>(t.bar) * grid_beat_key_bar + t.beat;
}

struct MasterView {
    std::array<float, 2> peak{};      // MAIN after the fader, decaying
    bool clip = false;                // CLIP latch (0066): lit until tapped
    float comp_gr_db = 0.0f;
    float limit_gr_db = 0.0f;
    std::array<float, 2> cue_peak{};
    // Issue #87 (MASTER at 400, 0066): the last 8 grid bars of MAIN's peak and
    // of both gain reductions (index 7 is the bar running now, `history_bar`).
    std::array<float, 8> peak_bars{};
    std::array<float, 8> comp_gr_bars{};
    std::array<float, 8> limit_gr_bars{};
    std::uint32_t history_bar = 0;
};

// Issue #87: the device's outputs as the app reports them (the device
// adapter, polled): all its outputs (-1: no device), the cue pair chosen
// (0: none, 1: outs 3/4, ...). CUE needs 4 outputs (0066, 0093) or another
// output device (issue #104, ADR 0128).
struct OutputsView {
    int device_outputs = -1;
    int cue_pair = 0;
    // Issue #104: the other output devices the CUE picker offers, by their
    // labels in the adapter's order ("HEADPHONES (REALTEK) 1/2"), the chosen
    // one (its label; empty: none, or a pair) and whether it is open now.
    std::vector<std::string> cue_devices;
    std::string cue_device;
    bool cue_device_open = false;
    [[nodiscard]] bool known() const noexcept { return device_outputs >= 0; }
    // A cue pair on the device (4 outputs or more).
    [[nodiscard]] bool has_pair() const noexcept { return device_outputs >= 4; }
    // CUE can be used: a pair, another device, or a device already chosen
    // (so a lost one can still be changed); NEEDS 4 OUTS otherwise (0128).
    [[nodiscard]] bool cue_available() const noexcept
    {
        return has_pair() || !cue_devices.empty() || !cue_device.empty();
    }
    // The chosen device is in the list now (false: lost or not plugged in).
    [[nodiscard]] bool cue_device_listed() const noexcept
    {
        for (const auto& d : cue_devices) {
            if (d == cue_device) {
                return true;
            }
        }
        return false;
    }
    friend bool operator==(const OutputsView&, const OutputsView&) = default;
};

// CLICK (issue #78; ADR 0066, 0070): polled, no events.
struct ClickView {
    bool on = false;                  // the top bar's CLICK
    float level_db = -6.0f;           // MASTER at 400 (-inf allowed)
    bool route_main = false;          // false: CUE (the default)
    bool on_cue = false;              // it goes to CUE now (CUE chosen and the pair live)
    std::uint32_t count_in_bars = 0;  // 0, 1 or 2
    std::uint32_t count_in_left = 0;  // clicks left in a count-in running now (0: none)
};

struct CpuView {
    float last = 0.0f;                // the last block's load (1.0: the deadline)
    float window_worst = 0.0f;        // the worst of the second running now
    float worst = 0.0f;               // the worst of the last full second (0070's readout)
    std::uint32_t voices = 0;
    std::uint64_t dropped_events = 0; // polled
    // Issue #79: the mean of the second running now, dropouts and the levels.
    double window_sum = 0.0;
    std::uint32_t window_count = 0;
    std::uint64_t overruns = 0;       // callbacks that took their whole budget or more
    std::uint64_t xruns = 0;          // the driver's xruns since the start (where it reports them)
    bool xruns_reported = false;      // the driver reports xruns
    CpuMonitor monitor;               // OK / HIGH / ALARM, the history
};

struct SceneView {
    std::uint32_t playing = 0;        // SceneId (0: none)
    std::uint32_t pending = 0;        // SceneId pending (see stop_all_pending)
    bool launch_pending = false;
    bool stop_all_pending = false;
    std::uint16_t bar = 0;            // scene_position: the bar within its length, and the length
    std::uint16_t bars = 0;
    // Issue #88: who launched the playing scene and the pending one
    // (SceneLaunchSource: hand; the SONG CHAIN adds chain), and the pending
    // launch's quantize.
    std::uint8_t source = 0;
    std::uint8_t pending_source = 0;
    std::uint8_t pending_quantize = 0;
};

// SOUND IN's take lengths (issue #81, ADR 0021, 0038): polled for the selected
// track. Which of 1, 2, 4, 8 bars fit the 30 s buffer at the tempo now (with
// the reason when not), the length chosen and the one STOP keeps now (the
// longest that fits, up to the chosen one).
struct TakeLengthView {
    std::array<bool, 4> fits{true, true, true, true};
    std::array<std::string, 4> reasons{};
    std::uint32_t chosen = 4;
    std::uint32_t effective = 4;
    // Issue #98: the take limit (REC's cap) and the engine's rate (a REC
    // take's elapsed time from engine sample times).
    double limit_seconds = 30.0;
    double sample_rate = 48000.0;
    friend bool operator==(const TakeLengthView&, const TakeLengthView&) = default;
};

// Playheads (issue #82, ADR 0025, 0042): the latest complete round of
// voice_position events, one per sounding layer (A or B) of every track.
// A round is shown once its last event (index count - 1) is in; a voice
// missing from it has ended; a round of count 0 clears them.
struct Playhead {
    double position = 0.0;            // the fractional frame of the shaped sound it reads (as heard)
    std::uint16_t slot = 0;           // the voice slot: a playhead's identity while the note sounds
    std::uint16_t tape_left_ms = engine::VoicePositionEvent::no_tape;
    std::uint8_t track = 0;
    std::uint8_t note = 0;
    bool b = false;                   // sound B's layer
    bool reverse = false;             // heading towards the sound's start
    // Issue #201 (ADR 0233): the zone of its sound's keymap the layer plays
    // (-1: not a keymap); its tape_left_ms is then no_tape.
    std::int16_t keymap_zone = -1;
    friend bool operator==(const Playhead&, const Playhead&) = default;
};

struct PlayheadsView {
    static constexpr std::size_t capacity = engine::VoicePositionEvent::max_count;
    std::array<Playhead, capacity> shown{};
    std::size_t count = 0;            // in `shown`
    std::uint64_t rounds = 0;         // rounds shown so far
    // The round being folded.
    std::array<Playhead, capacity> next{};
    std::size_t next_count = 0;
};

// Issue #89 (VISUALS): the latest note ons out of the engine (clip notes and
// arpeggiator steps) for the visuals' track words; `count` counts them all,
// so a reader takes the ones after the count it last saw.
struct NoteHit {
    std::uint8_t track = 0;
    std::uint8_t pitch = 0;
    std::uint8_t velocity = 0;
    bool arp = false;
    friend bool operator==(const NoteHit&, const NoteHit&) = default;
};

struct NoteLogView {
    static constexpr std::size_t capacity = 32;
    std::array<NoteHit, capacity> hits{};
    std::uint64_t count = 0;
    void push(const NoteHit& hit) noexcept
    {
        hits[count % capacity] = hit;
        ++count;
    }
    [[nodiscard]] const NoteHit& at(std::uint64_t index) const noexcept { return hits[index % capacity]; }
};

struct ViewState {
    std::array<TrackView, max_tracks> tracks{};
    std::size_t track_count = 0;      // polled
    std::size_t selected = 0;         // polled
    TransportView transport;
    MasterView master;
    OutputsView outputs;              // issue #87: reported by the app
    ClickView click;
    CpuView cpu;
    SceneView scene;
    // Issue #146 (ADR 0170, 0171): the SONG CHAIN's last chain_position event
    // (all zero: stopped).
    engine::ChainPositionEvent chain{};
    // Issue #80: the device's active input channels, reported by the app
    // (-1: unknown, no device). An input source beyond them is lost.
    int input_channels = -1;
    // Issue #274: the input permission (Android's RECORD_AUDIO) was refused:
    // the device has no inputs, and SOUND IN says why.
    bool input_refused = false;
    TakeLengthView take_length;       // issue #81: the selected track's, polled
    PlayheadsView playheads;          // issue #82
    NoteLogView notes;                // issue #89
    // Issue #98: the engine's sample time, from the latest playhead event
    // (one per block): a REC take's elapsed time.
    std::int64_t engine_time = 0;
    std::uint64_t events = 0;         // events folded so far

    // Issue #177: some track (of the engine's) is soloed: the others are
    // silent on MAIN (ADR 0203).
    [[nodiscard]] bool any_solo() const noexcept
    {
        for (std::size_t t = 0; t < track_count && t < max_tracks; ++t) {
            if (tracks[t].solo) {
                return true;
            }
        }
        return false;
    }
};

// What an event (or a poll) changed, for repainting only what shows it.
enum Dirty : std::uint32_t {
    dirty_none = 0,
    dirty_transport = 1u << 0, // transport, grid, tempo
    dirty_meters = 1u << 1,    // levels that move continuously
    dirty_tracks = 1u << 2,    // clip, launch, REC, STOP, key, sound state
    dirty_cpu = 1u << 3,
    dirty_scenes = 1u << 4,
    dirty_selection = 1u << 5,
    dirty_master = 1u << 6,    // CLIP latch, GR
    dirty_click = 1u << 7,     // CLICK settings, the count-in
    dirty_playheads = 1u << 8, // a new round of playheads (issue #82)
    dirty_shape = 1u << 9,     // the selected track's zone (issue #82; ViewModel::shape())
    dirty_midi_fx = 1u << 10,  // a MIDI FX chain or an arp's step (issue #84; ViewModel::midi_fx())
    dirty_clip_bar = 1u << 11, // the CLIP BAR: its clip, usage, history, REC, heard notes, sounding pitches (issue #85)
    dirty_track_fx = 1u << 12, // the selected track's FX chain, COMP, channel, CUE (issue #86; ViewModel::track_fx())
    dirty_master_tab = 1u << 13, // the master chain, CUE and the outputs (issue #87; ViewModel::master_tab())
    dirty_modulators = 1u << 14, // the modulator bank: types, settings, ON, target counts (issue #120; ViewModel::modulators())
    dirty_chain = 1u << 15,      // the SONG CHAIN: its steps, LOOP, or a chain_position event (issue #146; ViewModel::chain())
    dirty_spectrum = 1u << 16,   // a SPECTRUM tap's curve or peak line moved (issue #224; ViewModel::spectrum())
};

// Folds one engine event into the state. Meter peaks take the larger of
// the event and the shown level (decay() brings them down).
std::uint32_t fold_event(ViewState& state, const engine::Event& event) noexcept;

// Meter fall-back over `seconds` (dB per second); dirty_meters while any
// level still shows.
inline constexpr float meter_fall_db_per_second = 24.0f;
std::uint32_t decay_meters(ViewState& state, double seconds) noexcept;

} // namespace pun::ui
