// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The view model (issue #76): the UI's only link to the engine. On the
// message thread, once per displayed frame, update() drains the engine's
// event queue into ViewState (fold_event), polls the few values that come
// without events (track count, selection, a track's sound), rolls the CPU
// window and lets the meters fall. Screens read state() and send commands
// through the methods below; they never touch the engine.
//
// It is the engine event queue's single consumer. Other readers of the raw
// events (the utility window, `--utility`) get each drained event through
// the event tap, in order, during update().

#include <pun/engine/add_last.hpp>
#include <pun/engine/clip.hpp>
#include <pun/engine/clip_edit.hpp>
#include <pun/engine/command.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/record.hpp>
#include <pun/engine/event.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/take.hpp>
#include <pun/engine/track.hpp>
#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/set_history.hpp>
#include <pun/ui/spectrum_demo.hpp>
#include <pun/ui/spectrum_taps.hpp>
#include <pun/ui/trim_audition.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pun::engine {
class Engine;
}

namespace pun::ui {

// Issue #120 (ADR 0064, 0157): a short history of a modulator's output, for
// its tile's moving trace. A point is kept every interval_ms (the readout is
// sampled once per frame); the last `capacity` points are drawn, oldest
// first.
class ModTrace {
public:
    static constexpr std::size_t capacity = 64;
    static constexpr double interval_ms = 1000.0 / 30.0; // 64 points: about 2.1 s
    // Keeps `value` (0..1, clamped) when interval_ms have passed since the
    // last point kept (the first always is); true when it did.
    bool push(float value, double now_ms) noexcept;
    void clear() noexcept;
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    // The i-th point kept, 0 the oldest.
    [[nodiscard]] float at(std::size_t i) const noexcept;
    // The newest point (0 when empty).
    [[nodiscard]] float last() const noexcept { return size_ == 0 ? 0.0f : at(size_ - 1); }
    // Counts the points kept since made: the trace changed when it moved.
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_; }

private:
    std::array<float, capacity> ring_{};
    std::size_t head_ = 0; // where the next point goes
    std::size_t size_ = 0;
    double last_ms_ = 0.0;
    std::uint64_t revision_ = 0;
};

class ViewModel {
public:
    // Commands go through `send` (the app passes the engine's command
    // queue; on the message thread, the queue's one producer).
    using CommandSink = std::function<bool(const engine::Command&)>;
    using EventTap = std::function<void(const engine::Event&)>;

    ViewModel(engine::Engine& engine, CommandSink send);

    // Once per frame, message thread. `now_ms`: a monotonic clock. Returns
    // the Dirty bits of what changed since the last update.
    std::uint32_t update(double now_ms);

    [[nodiscard]] const ViewState& state() const noexcept { return state_; }

    void set_event_tap(EventTap tap) { tap_ = std::move(tap); }

    // Commands (the first few; the blocks add theirs).
    bool play();
    bool stop();
    bool toggle_play();
    // Issue #451 (ADR 0477): typed and - / + are undo steps ("TEMPO 120.00";
    // a - / + run folds into one), TAP is not (a move played live).
    enum class TempoBy : std::uint8_t { typed, plus_minus, tap };
    bool set_tempo(double bpm, TempoBy by = TempoBy::typed);
    // The set's meter (ADR 0323), 3 or 4 beats a bar, from the grid's next
    // bar line; state().transport.set_beats_per_bar shows it at once.
    bool set_beats_per_bar(std::uint32_t beats_per_bar);
    // The set's launch quantize (ADR 0404, issue #371): BAR, BEAT or NOW (project
    // reads as BAR), set on the engine at once (saved with the set; a change
    // marks it changed); state().transport.launch_quantize shows it at once.
    void set_launch_quantize(engine::LaunchQuantize quantize);
    bool select_track(std::size_t track);
    bool panic(bool hold = false);
    void clear_master_clip();
    // CLICK (issue #78): engine settings, set at once; state().click shows
    // them from the next update().
    void set_click_on(bool on);
    void toggle_click();
    bool set_click_level_db(float db);
    void set_click_route_main(bool main);
    bool set_count_in_bars(std::uint32_t bars);
    // Issue #79: the driver's xrun count (a running total; -1: not reported),
    // polled by the app from the device adapter each frame; and a tap on the
    // CPU readout. `device_start` changes whenever a device starts: dropouts
    // in its first second with callbacks don't count (issue #319).
    void report_xruns(int total, std::uint64_t device_start = 0);
    void clear_cpu_alarm();

    // Issue #80 (the TRACKS row), by engine track. Engine settings, shown in
    // state() at once (and polled four times a second, as anything else may
    // change them too). False for a track out of range.
    bool set_track_mute(std::size_t track, bool on);
    bool set_track_solo(std::size_t track, bool on); // issue #177 (ADR 0203)
    // Issue #290 (ADR 0332): the MUTE/SOLO button. Sets the track's mute and
    // solo as one (the one turning on first, so nothing else is heard for a
    // moment); cycle_ goes to the next state from what the track shows.
    bool set_track_mute_solo(std::size_t track, MuteSolo state);
    bool cycle_track_mute_solo(std::size_t track);
    bool set_track_source(std::size_t track, const engine::TrackSource& source);
    bool set_track_monitor(std::size_t track, bool on);
    // Stops the track's clip at once (a deleted track).
    bool stop_track_clip(std::size_t track);
    // Issue #92: deletes the track from the engine's side: its clip stops,
    // it unmutes, its monitor goes off, its source to none and its sound is
    // cleared (Engine::clear_track_sound; the master and other tracks stay),
    // so + ADD taking the engine track again gets an empty track. Issue
    // #172: everything else goes back to a fresh set's too
    // (Engine::reset_track: zone settings, channel, COMP,
    // TRACK FX, MIDI FX, CUE, take length, its scene slots, the
    // modulation assigned to it; modulators listening to it go to SEL).
    // Shown in state() at once. False for a track out of range.
    bool delete_track(std::size_t track);
    // + ADD's engine side (0052, issue #172): the track reset as above (an
    // engine track may hold what a set saved for a deleted track), then
    // listening on IN 1-2, monitor off, not muted. False for a track out of
    // range.
    bool new_track(std::size_t track);
    // DUPLICATE (issue #233, ADR 0268, 0269): `dst` becomes a copy of `src`
    // (Engine::duplicate_track: MUTED, not SOLO, its clips independent
    // copies, playing in sync if src plays). The copy's sound, source,
    // monitor and MUTE show in state() at once (the polls confirm them); the
    // selection stays (the TRACKS row selects the copy). The engine's result
    // as it is: refused, nothing changed (queue_full: a partial copy).
    engine::Engine::DuplicateTrackResult duplicate_track(std::size_t src, std::size_t dst);
    // The device's active input channels (-1: no device), polled by the app.
    void report_input_channels(int channels);
    // Issue #274: whether the input permission was refused (the app's).
    void report_input_refused(bool refused);
    // Issue #81 (SOUND IN), by engine track. STOP: a stop_take command
    // through the sink (arms; armed, keeps at once). The take length: an
    // engine setting (refused with its reason when it does not fit), shown
    // in state().take_length at once. False / refused for a track out of
    // range.
    bool press_stop(std::size_t track, engine::SoundSlot into = engine::SoundSlot::a); // B: STOP INTO B (#83)
    // Issue #98 (ADR 0121): KEEP N BARS (1, 2 or 4; arms, a second press
    // keeps at once) and REC (starts a take; the next press stops and keeps
    // it), through the sink. False for a track out of range or another N.
    bool press_keep(std::size_t track, std::uint32_t bars, engine::SoundSlot into = engine::SoundSlot::a);
    bool press_take_rec(std::size_t track, engine::SoundSlot into = engine::SoundSlot::a);
    // Issue #456 (set-wide UNDO): the takes the copier kept land here, each
    // a step of the set's UNDO ("TAKE 03 A"); update() calls it every frame.
    // Returns how many landed.
    std::size_t land_takes();
    engine::TakeLengthCheck set_take_length(std::size_t track, std::uint32_t bars);
    // A loaded sound (RECENT SOUNDS, a file): `snapshot` becomes the track's
    // instrument (Engine::publish, on this thread: the control thread), and
    // has_sound shows at once. False for a track out of range or no snapshot.
    bool publish_sound(std::size_t track, std::unique_ptr<const engine::ProjectSnapshot> snapshot);
    // Issue #82 (SHAPE): the selected track's zone as last published (a
    // copy, taken when the engine's serial for it moves, checked every
    // update()), and publishing an edited zone (S, E, L, the envelope) on
    // this thread; shown in shape() at once. False for a track out of range.
    // Issue #83: the key of each sound (A, B) of the selected track, polled
    // every update() (Engine::key_status; dirty_shape when it changes).
    struct ShapeKey {
        bool keyed = false;      // the sound has a source: its root is detected or set by hand
        bool analyzing = false;
        bool armed = false;      // SET ROOT waits for a note for this sound
        engine::RootOrigin origin = engine::RootOrigin::given;
        std::uint8_t note = 60;
        double cents = 0.0;      // the sound's pitch above the root
        friend bool operator==(const ShapeKey&, const ShapeKey&) = default;
    };
    // Issue #189 (ADR 0216): a BARS sound with KEEP PITCH waiting for its
    // stretched copy (Engine::ShapeStatus::stretching), and how far the copy
    // is, in whole percents; polled every update() only for such a sound
    // (dirty_shape when it changes).
    struct ShapeStretch {
        bool stretching = false;
        int percent = 0;
        friend bool operator==(const ShapeStretch&, const ShapeStretch&) = default;
    };
    struct ShapeZone {
        std::size_t track = ~std::size_t{0};
        bool has_zone = false;
        engine::SamplerZone zone;
        std::uint64_t serial = 0;
        std::array<ShapeKey, 2> keys{};
        std::array<ShapeStretch, 2> stretch{};
    };
    [[nodiscard]] const ShapeZone& shape() const noexcept { return shape_; }
    bool publish_zone(std::size_t track, const engine::SamplerZone& zone);
    // Issue #201 (ADR 0233): the keymap editor's key strip, AUDITION and PLAY
    // RANGE play a note on a track (a note on / off through the sink, as a
    // played key). False for a track out of range or a full queue.
    bool play_note(std::size_t track, std::uint8_t note, float velocity, bool on);
    // Issue #169 (ADR 0191): OSC. The track's sound in `slot` becomes an
    // oscillator at once (SINE, OCT 0, 0 cents, phase 0; ui::with_osc), the
    // rest of its zone kept; published as publish_zone. False for a track
    // out of range.
    bool make_osc(std::size_t track, engine::SoundSlot slot = engine::SoundSlot::a);
    // Issue #353 (ADR 0374): SPEECH, likewise (ui::with_speech).
    bool make_speech(std::size_t track, engine::SoundSlot slot = engine::SoundSlot::a);
    // A SPEECH sound's settings changed by `change`, published as
    // publish_zone; its renders stay while its voice, language and rate do.
    // False when it isn't SPEECH, or nothing changed. Issue #418: a voice of
    // the other kind (CLASSIC, NEURAL) moves the movement controls still at
    // the old kind's settings to the new one's (ui::move_speech_kind).
    bool edit_speech(std::size_t track, engine::SoundSlot slot,
                     const std::function<void(engine::SpeechSettings&)>& change);
    // The TEXT of the clip playing on the track, when it has words to sing
    // (its notes sing that); "" when they sing the sound's.
    [[nodiscard]] std::string clip_speech(std::size_t track) const;
    // What the engine still needs rendered, and the words of the clip the
    // CLIP BAR shows (issue #354: one stopped plays nowhere); and taking it
    // (SpeechWork).
    [[nodiscard]] std::vector<engine::SpeechRequest> missing_speech() const;
    void add_speech(const engine::SpeechRequest& request, const std::shared_ptr<const engine::SpeechAudio>& speech);
    // Issue #182 (ADR 0208): what a factory sound sets on a track, as the
    // engine has it (Engine::capture_track, capture_channel,
    // capture_modulators), and setting it (restore_track, the channel's
    // TRACK FX and MIDI FX only: its level, pan, MUTE and SOLO stay as
    // they are now, and restore_modulator_bank). Shown in state() at once.
    // False for a track out of range or a full queue.
    [[nodiscard]] TrackSound track_sound(std::size_t track) const;
    bool apply_track_sound(std::size_t track, const TrackSound& sound);
    // Issue #448 (FROM SET, ADR 0471): the whole channel strip set
    // (Engine::restore_track_channel: Level, Pan, MUTE, SOLO, VARI, COMP,
    // TRACK FX, MIDI FX; only what differs), shown at once. A step of the
    // channel (#461). False for a track out of range or a full queue.
    bool apply_track_channel(std::size_t track, const engine::SetChannel& channel);
    // Issue #448: a clip taken out of the store when nothing uses it (no
    // track plays or waits for it, no scene slot holds it, no REC pass); a
    // step of the clips (#461). False when it is used (it stays) or isn't
    // there.
    bool remove_unused_clip(engine::ClipId clip);
    // Issue #83: the zone last published for any track (a copy; nullopt for
    // none), e.g. to put a loaded sound into its B.
    [[nodiscard]] std::optional<engine::SamplerZone> track_zone(std::size_t track) const;
    // Issue #106 (ADR 0130, 0133): SHAPE's trim audition. SHAPE grabs,
    // follows and releases it (trim_audition()); sync_audition(), once per
    // frame after SHAPE's drag, pushes it to the engine's audition voice (a
    // push refused by a full queue goes again at the next sync) and lets go
    // of an audition whose track is no longer the selected one. True when
    // the engine has what SHAPE wants. The engine's audition_playing() /
    // audition_on_cue() as of its last block (the HEARING line).
    [[nodiscard]] TrimAudition& trim_audition() noexcept { return audition_; }
    [[nodiscard]] const TrimAudition& trim_audition() const noexcept { return audition_; }
    bool sync_audition();
    [[nodiscard]] bool audition_playing() const noexcept;
    [[nodiscard]] bool audition_on_cue() const noexcept;
    // Issue #83, SHAPE's ROOT (the engine's root by hand, ADR 0034): - / + by
    // semitones, the Fine (the sound's cents above the root), SET ROOT armed
    // for a sound (the next played note), back to the detected root. Shown
    // in shape().keys at once. False when the engine refused (no source).
    bool nudge_root(std::size_t track, engine::SoundSlot sound, int semitones);
    bool set_root_cents(std::size_t track, engine::SoundSlot sound, double cents);
    void arm_set_root(engine::SoundSlot sound, bool armed);
    bool clear_root(std::size_t track, engine::SoundSlot sound);
    // Issue #84 (the MIDI FX row, ADR 0059): the selected track's chain as
    // the engine has it (Engine::track_midi_fx, polled every update(): the
    // chain's own short lock, never the audio thread's; dirty_midi_fx when
    // it changes, e.g. a CHORD capture writing its parameters back), and the
    // chain edits, through the engine's MIDI FX calls on this thread (the
    // control side). The row keeps a chain packed from slot 0 (an effect
    // removed: the later ones move left), so its tiles are the slots. Shown
    // in midi_fx() at once. False when the engine refused (a track or slot
    // out of range, an empty slot, a full chain, NaN).
    struct MidiFxView {
        std::size_t track = ~std::size_t{0};
        engine::MidiFxChainStatus chain;
    };
    [[nodiscard]] const MidiFxView& midi_fx() const noexcept { return midi_fx_; }
    // Any track's chain (a mapping pinned to a track).
    [[nodiscard]] engine::MidiFxChainStatus track_midi_fx(std::size_t track) const;
    // + ADD: the new effect after the last one (on). The slot it went into.
    std::optional<std::size_t> add_midi_fx(std::size_t track, engine::MidiFxType type);
    bool replace_midi_fx(std::size_t track, std::size_t slot, engine::MidiFxType type);
    bool remove_midi_fx(std::size_t track, std::size_t slot);
    bool duplicate_midi_fx(std::size_t track, std::size_t slot);
    bool move_midi_fx(std::size_t track, std::size_t slot, int direction);
    bool set_midi_fx_on(std::size_t track, std::size_t slot, bool on);
    bool set_midi_fx_param(std::size_t track, std::size_t slot, std::size_t index, float value);
    bool set_midi_fx_bypass(std::size_t track, bool on);

    // Issue #86 (the TRACK FX tab, ADR 0060, 0067): the selected track's
    // channel as the engine has it, polled every update() (the FX chain's
    // status under its own short lock, never the audio thread's; the rest
    // atomics); dirty_track_fx when any of it changes. Edits go to the
    // engine's TRACK FX, compressor, channel and CUE calls on this
    // thread, and show in track_fx() at once. Slots never move (0060): an
    // effect goes into the slot asked for. False when the engine refused (a
    // track or slot out of range, an empty slot, NaN).
    struct TrackFxView {
        std::size_t track = ~std::size_t{0};
        engine::FxChainStatus chain;
        engine::TrackCompressorStatus comp;
        engine::Engine::TrackChannelStatus channel;
        bool cue = false;
        bool cue_live = false;        // the cue pair is live (else a cued track stays on MAIN, 0093)
        bool solo = false;            // issue #177: the track's SOLO
        bool any_solo = false;        // some track is soloed (this one silent unless soloed or muted)
        double sample_rate = 48000.0;
    };
    [[nodiscard]] const TrackFxView& track_fx() const noexcept { return track_fx_; }
    // Issue #215: the grid's beat now (an atomic the audio thread writes each
    // block), for AUTOPAN's live dot; it runs while stopped too.
    [[nodiscard]] double grid_beat_position() const noexcept;
    // Issue #357 (HUM's SING): what a track listens to (its buffer read from
    // this thread), the input latency its takes are shifted by, and clicks
    // in the grid's bars [from, to) while stopped (Engine::set_click_bars).
    [[nodiscard]] engine::Engine::TrackStatus track_listens(std::size_t track) const { return engine_.track_status(track); }
    [[nodiscard]] std::int64_t input_latency() const noexcept { return engine_.input_latency(); }
    void set_click_bars(std::uint32_t from_bar, std::uint32_t to_bar) noexcept { engine_.set_click_bars(from_bar, to_bar); }
    // Issue #338: the step a CHOP slot sounds now and the pattern playing (an
    // atomic the audio thread writes each block).
    [[nodiscard]] engine::FxPlayingStep track_fx_step(std::size_t track, std::size_t slot) const noexcept
    {
        return engine_.track_fx_step(track, slot);
    }
    // Any track's (a mapping pinned to a track).
    [[nodiscard]] TrackFxView track_fx_of(std::size_t track) const;
    bool set_track_fx(std::size_t track, std::size_t slot, engine::EffectType type); // add or replace
    bool remove_track_fx(std::size_t track, std::size_t slot);
    bool duplicate_track_fx(std::size_t track, std::size_t slot);
    bool move_track_fx(std::size_t track, std::size_t slot, int direction);
    bool set_track_fx_on(std::size_t track, std::size_t slot, bool on);
    bool set_track_fx_mix(std::size_t track, std::size_t slot, float mix);
    bool set_track_fx_param(std::size_t track, std::size_t slot, std::size_t index, float value);
    bool set_track_fx_rate_source(std::size_t track, std::size_t slot, std::size_t modulator); // issue #302
    bool set_track_fx_bypass(std::size_t track, bool on);
    bool set_track_comp_on(std::size_t track, bool on);
    bool set_track_comp_auto(std::size_t track, bool on);
    bool set_track_comp_param(std::size_t track, engine::CompParam param, float value);
    bool set_track_level(std::size_t track, float db);
    bool set_track_pan(std::size_t track, float pan);
    // Issue #297 (ADR 0340): VARI, the track's live speed: as set (an atomic
    // of the engine's, so a set opened, DUPLICATE or a reset shows at once),
    // and setting it (x0.25..x4, clamped; heard by the notes playing too).
    [[nodiscard]] float track_vari(std::size_t track) const noexcept { return engine_.track_vari(track); }
    bool set_track_vari(std::size_t track, float vari);
    bool set_track_cue(std::size_t track, bool on);
    // The CLIP block (0060): lit until tapped.
    void clear_track_clip(std::size_t track);

    // Issue #87 (the MASTER tab, ADR 0066, 0248): the master COMP ▸ LIMIT,
    // the master fader, CUE (the pair live, CUE MIX, CUE level, the tracks on
    // cue; no returns since ADR 0245), polled every update() (atomics;
    // dirty_master_tab when any of it changes). Edits go to the engine's calls on this thread and show
    // in master_tab() at once. False when the engine refused (NaN, out of
    // range).
    struct MasterTabView {
        engine::TrackCompressorStatus comp; // the master COMP
        engine::MasterLimiterStatus limit;
        float level_db = 0.0f;              // the master level: -inf..+6 dB
        bool cue_live = false;              // the cue pair is live (0093)
        float cue_mix = 0.3f;               // MAIN's share of the cue output
        float cue_level_db = 0.0f;
        std::array<bool, max_tracks> cue{}; // the tracks on cue
        std::size_t track_count = 0;
        double sample_rate = 48000.0;
        bool panic_holding = false;         // PANIC HOLD's fade runs
    };
    [[nodiscard]] const MasterTabView& master_tab() const noexcept { return master_tab_; }
    bool set_master_comp_on(bool on);
    bool set_master_comp_auto(bool on);
    bool set_master_comp_param(engine::CompParam param, float value);
    bool set_master_limit_on(bool on);
    bool set_master_limit_true_peak(bool on);
    bool set_master_limit_param(engine::LimitParam param, float value);
    bool set_master_level(float db);
    bool set_cue_mix(float main_share);
    bool set_cue_level(float db);
    // One tap sends every cued track back to MAIN (0066).
    void cue_all_to_main();
    // The device's outputs (all of them; -1: no device) and the cue pair
    // chosen, reported by the app (the device adapter); state().outputs.
    void report_outputs(int device_outputs, int cue_pair);
    // Issue #104: with the other output devices and the chosen cue device.
    void report_outputs(const OutputsView& outputs);
    // Debug (--demo-master): changes the polled view (a live cue pair
    // without a 4-output device).
    using MasterOverlay = std::function<void(MasterTabView& view)>;
    void set_master_overlay(MasterOverlay overlay) { master_overlay_ = std::move(overlay); }

    // Issue #120 (the MODULATORS tab, ADR 0064, 0136, 0147, 0157): the bank
    // as the engine has it (Engine::modulation(), the control thread's copy:
    // each modulator's type, settings and ON, and how many targets each has),
    // polled every update(); dirty_modulators when any of it changes. The
    // outputs come from Engine::mod_readout() (this is its one reader), read
    // once per update(), and go into each modulator's trace. Edits go to the
    // engine's modulation calls and show at once. False when the engine
    // refused (out of range, no type, invalid settings).
    struct ModulatorsView {
        std::array<engine::ModulatorSettings, engine::modulator_count> settings{};
        std::array<std::uint16_t, engine::modulator_count> targets{}; // assignments of each modulator
        std::size_t assignments = 0;                                  // in the bank, of 256
        // From the latest readout (0 / -1 / false before the first one):
        std::array<float, engine::modulator_count> output{}; // 0..1
        std::array<int, engine::modulator_count> step{};     // STEP's playing step; -1
        std::array<bool, engine::modulator_count> sounding{};
        // Issue #301 (ADR 0345): the synced length playing, an index of its
        // control's list (ModulatorReadout::length); -1: none, or no readout.
        std::array<int, engine::modulator_count> length = [] {
            std::array<int, engine::modulator_count> none{};
            none.fill(-1);
            return none;
        }();
        std::uint64_t readout_serial = 0;
        std::array<ModTrace, engine::modulator_count> traces{};
        // Issue #124 (the target list): the bank's assignments in bank order
        // (the control thread's copy; a depth, polarity or SEL change is
        // dirty_modulators), and the latest readout's, per assignment (its
        // resolved target, active, base / value in the target's 0..1; empty
        // before the first readout).
        std::vector<engine::ModAssignment> list;
        std::vector<engine::ModAssignmentReadout> readouts;
        // Issue #259 (SCENE, ADR 0303): each SCENE modulator's set values
        // (the control thread's copy, by scene id; a change is
        // dirty_modulators), and the current scene SCENE modulators follow
        // (the latest readout's; no_scene: none, or before the first).
        std::array<std::vector<engine::ModSceneValue>, engine::modulator_count> scene_values{};
        engine::SceneId scene = engine::no_scene;
    };
    [[nodiscard]] const ModulatorsView& modulators() const noexcept { return modulators_; }
    bool set_modulator(std::size_t modulator, const engine::ModulatorSettings& settings);
    bool set_modulator_on(std::size_t modulator, bool on);
    // Issue #121 (the editor): one setting, by the type's enum (the engine
    // clamps and rounds it to the type's range).
    bool set_modulator_setting(std::size_t modulator, std::size_t setting, float value);
    bool clear_modulator(std::size_t modulator);
    // Issue #259: a SCENE modulator's value for a scene, set or back to
    // unset (Engine::set_modulator_scene_value, unset_modulator_scene_value).
    bool set_modulator_scene_value(std::size_t modulator, engine::SceneId scene, float value);
    bool unset_modulator_scene_value(std::size_t modulator, engine::SceneId scene);
    // Adds an assignment (or changes its depth and polarity): the demo's
    // target counts; assign mode itself is #125.
    bool assign_modulation(const engine::ModAssignment& assignment);
    // Issue #124 (the target list's bin): removes the one assignment.
    bool remove_modulation(std::size_t modulator, const engine::ModAddress& target, bool follow_selected);
    // The type in a target's slot (Engine::mod_target_kind: an EffectType, a
    // MidiFxType, a ModType; 0 elsewhere), the engine's tracks and the
    // selected track (SEL), for the target list's names and units.
    [[nodiscard]] std::uint8_t mod_target_kind(const engine::ModAddress& address) const
    {
        return engine_.mod_target_kind(address);
    }
    [[nodiscard]] std::size_t mod_track_count() const noexcept { return engine_.mod_params().track_count(); }
    [[nodiscard]] std::size_t mod_selected_track() const noexcept { return engine_.selected_track(); }
    // Debug (--demo-modulators): changes the outputs read from the readout
    // (moving traces without an audio device), before they go into the
    // traces.
    using ModulatorsOverlay = std::function<void(ModulatorsView& view, double now_ms)>;
    void set_modulators_overlay(ModulatorsOverlay overlay) { modulators_overlay_ = std::move(overlay); }

    // Issue #85 (the CLIP BAR, ADR 0056): the clip the bar shows for the
    // selected track and what goes with it, polled every update() (the
    // track's clip through its seqlock, the store's current version, the
    // history's counts, REC's phase; the uses four times a second and on a
    // change, the notes heard ten times a second); dirty_clip_bar when any
    // of it changes.
    //   - The clip: the track's current one (playing, else waiting; a launch
    //     sent but not yet taken counts). A track with none shows no clip
    //     (ADR 0359), except a clip stopped on it, while it stays selected
    //     (ADR 0360).
    //   - `heard`: what + ADD LAST would add now (its window and placement,
    //     0068), less what the clip has: the dashed cells.
    // ViewModel::update() also runs Engine::update_recording() (● REC's
    // passes go into their clips as they loop); finished_passes() gives
    // the passes the last update() finished.
    struct ClipBarView {
        std::size_t track = ~std::size_t{0};
        engine::TrackClip on_track;           // the track's clip (with repoints in flight)
        engine::ClipId clip = engine::no_clip; // the clip shown
        std::shared_ptr<const engine::Clip> shown;
        engine::ClipUsage usage;
        std::string undo_label;               // the set's next UNDO (issue #459; empty: nothing to undo)
        bool locked = false;                  // a REC pass is armed or recording into it: edits refused
        engine::RecStatus rec;                // the track's REC phase
        std::vector<engine::ClipNote> heard;  // played in the last clip length, not in the clip (clip ticks)
    };
    [[nodiscard]] const ClipBarView& clip_bar() const noexcept { return clip_bar_; }
    [[nodiscard]] const std::vector<engine::RecordResult>& finished_passes() const noexcept { return passes_; }
    // Edits of the shown clip from the selected track (a copy when it is
    // used elsewhere and not LINKED; the bar follows the result's clip).
    // Issue #459: each is a step of the set's UNDO, named "<what> <CLIP>"
    // ("TAP G3 1.3 CLIP_001"); a gesture (continues_gesture: a drag) is one.
    engine::ClipEditResult edit_clip(const engine::ClipEdit& edit, bool continues_gesture = false,
                                     std::string_view what = {});
    engine::ClipEditResult edit_clip_contents(engine::ClipContents contents, bool continues_gesture = false,
                                              std::string_view what = {});
    // Issue #354: a clip's TEXT, as edited from `track`. The bar follows when
    // it shows that clip; another track or clip may be there by now.
    engine::ClipEditResult set_clip_text(std::size_t track, engine::ClipId clip, std::string text,
                                         bool continues_gesture = false);
    // PRINT FX (issue #446, ADR 0469): the shown clip through the selected
    // track's MIDI FX into a new clip in its place (Engine::print_midi_fx);
    // the bar follows the print. A step of the set's UNDO (issue #459): its
    // undo puts the original back and the effects ON.
    engine::PrintFxResult print_midi_fx();
    // + ADD LAST on the selected track; a clip it makes is launched there
    // (at the project's quantize). A step (issue #459).
    engine::AddLastResult add_last();
    // + ADD LAST's length for a new clip (issue #372, ADR 0404): the set's,
    // kept by the engine (1, 2, 4 or 8 bars; a change marks the set changed).
    [[nodiscard]] std::uint32_t add_last_bars() const noexcept { return engine_.add_last_bars(); }
    void set_add_last_bars(std::uint32_t bars); // an undo step (issue #451)
    // ● REC on the selected track (options for the press that arms).
    bool press_rec(const engine::RecordOptions& options);
    // The shown clip launched on the selected track at its quantize (0065),
    // or the track's clip stopped at it.
    bool launch_clip();
    bool stop_clip();
    // NEW: an empty clip (1 bar, 1/16) launched on the selected track; a
    // RECENT CLIPS load: `contents` as a new clip, launched. The id (no_clip:
    // refused). Issue #459: a step each ("NEW CLIP", `label` or "RECENT
    // <NAME>"); its undo takes the clip out once nothing plays it (ADR 0477
    // item 7: a clip playing plays on), its redo brings it back under its id.
    engine::ClipId new_clip();
    engine::ClipId add_clip(engine::ClipContents contents, std::string label = {});
    // Issue #186 (SLICE TO CLIP): `contents` as a new clip launched on the
    // selected track, the CLIP BAR's clip, written as one edit of an empty
    // clip of its bars, STEP and quantize (launched as NEW's). Issue #459:
    // one step, `label` (HUM TO CLIP's, SLICE TO CLIP's).
    engine::ClipId add_clip_as_edit(engine::ClipContents contents, std::string label = "NEW CLIP");
    bool set_clip_linked(bool linked); // a step (issue #459): "SHARE LINKED <CLIP>"
    // A clip launched on any track at its quantize (a second use: the
    // CLIP BAR's demo; scenes later).
    bool launch_clip_on(std::size_t track, engine::ClipId clip);
    // Any clip's current version (nullptr: none), e.g. a copy's original.
    [[nodiscard]] std::shared_ptr<const engine::Clip> clip(engine::ClipId id) const;

    // Debug (--demo-clip-bar): changes the track's clip and the clip's uses
    // as polled (each call gets one of them), to show a launched clip and
    // its uses without an audio device taking the launches.
    using ClipBarOverlay = std::function<void(engine::TrackClip* on_track, engine::ClipUsage* usage)>;
    void set_clip_bar_overlay(ClipBarOverlay overlay) { clip_bar_overlay_ = std::move(overlay); }

    // Issue #88 (the SCENES view, ADR 0074, 0098-0100): the scenes in order,
    // the scene launch state, every track's clip with its scene tags, and the
    // clips the grid shows (in a slot or on a track), polled every update():
    // the scene store's publish count (the scenes are copied only when it
    // moves), the launch state (one atomic), the tracks' clips (seqlocks);
    // the clips when one of those moves and four times a second (a CLIP BAR
    // edit, a use). dirty_scenes when any of it changes. Edits and launches
    // go to the engine's scene calls on this thread and show at once.
    struct SceneRow {
        engine::SceneId id = engine::no_scene;
        std::uint64_t version = 0;
        engine::SceneContents contents;
        std::uint32_t length_bars = 1; // AUTO: the longest clip in its slots (1 if none)
        friend bool operator==(const SceneRow&, const SceneRow&) = default;
    };
    struct SceneClip {
        engine::ClipId id = engine::no_clip;
        std::uint64_t version = 0;
        std::string name;
        // ADR 0323: its length in beats, and in bars of the set's meter (a
        // part bar rounded up), read in `beats_per_bar`.
        std::uint32_t beats = 4;
        std::uint32_t beats_per_bar = 4;
        std::uint32_t bars = 1;
        // The first bar of the meter as 1/16 steps: a note starts in it; 16 in
        // 4/4, the first 12 in 3/4 (first_bar_steps).
        std::array<bool, 16> first_bar{};
        std::uint32_t first_bar_steps = 16;
        std::size_t uses = 0;             // slots and tracks (ClipUsage::uses)
        bool linked = false;
        engine::LaunchQuantize quantize = engine::LaunchQuantize::project;
        friend bool operator==(const SceneClip&, const SceneClip&) = default;
    };
    struct ScenesView {
        std::vector<SceneRow> scenes;      // in order
        std::uint32_t generation = 0;      // the store's publish count
        engine::SceneLaunchState launch;
        std::array<engine::TrackClip, max_tracks> tracks{};
        std::vector<SceneClip> clips;      // by id
        [[nodiscard]] const SceneClip* clip(engine::ClipId id) const noexcept;
        [[nodiscard]] const SceneRow* find(engine::SceneId id) const noexcept;
        // Its position in the order (scenes.size() if none).
        [[nodiscard]] std::size_t index_of(engine::SceneId id) const noexcept;
    };
    [[nodiscard]] const ScenesView& scenes() const noexcept { return scenes_; }
    // Issue #328 (a cell's clip list, ADR 0362): every clip in the set, by
    // id, as the grid's clips are (uses 0: in no slot, on no track). Built
    // on each call (when the list opens or the scenes change).
    [[nodiscard]] std::vector<SceneClip> set_clips() const;
    // Issue #330 (HEAR in the clip list, ADR 0362): the engine's HEAR player
    // (Engine::start_hear / stop_hear, issue #327). False when the engine
    // refused (a full queue, no such track or clip). hear_status() as of the
    // engine's last block.
    bool start_hear(std::size_t track, engine::ClipId clip);
    bool stop_hear();
    [[nodiscard]] engine::HearStatus hear_status() const noexcept;
    // Launches (0099, issue #75): a scene at its quantize; one cell (its
    // track alone, tagged with the scene); STOP ALL; a track's ■ STOP.
    bool launch_scene(engine::SceneId scene);
    bool launch_cell(engine::SceneId scene, std::size_t track);
    bool stop_all();
    bool stop_track(std::size_t track);
    // The scene store (0098): + SCENE (empty, at `at`: past the end last),
    // CAPTURE (a new scene from what every track plays now, last), DUP,
    // the two-step delete, MOVE ▲ ▼ (direction -1 / +1). Issue #460: each
    // is a step of the set's UNDO ("NEW SCENE_005", "DELETE SCENE_002"...;
    // a delete holds its SONG CHAIN steps and SCENE modulator values, DUP
    // the values it copies); undone, a new scene is taken out, and redone
    // comes back under its id. Nothing that plays stops.
    engine::SceneId create_scene(engine::SceneContents contents = {}, std::size_t at = engine::no_index);
    engine::SceneId capture_scene();
    engine::SceneId duplicate_scene(engine::SceneId scene);
    bool delete_scene(engine::SceneId scene);
    bool move_scene(engine::SceneId scene, int direction);
    // A step named by what changed ("LENGTH SCENE_002", "TEMPO SCENE_002"):
    // a run of LENGTH, TEMPO or RAMP - / + on a scene folds into one.
    engine::SceneEditResult edit_scene(engine::SceneId scene, engine::SceneContents contents,
                                       bool continues_gesture = false);
    // PUT, PASTE and CLEAR (no_clip): one step each ("PUT T03 SCENE_002").
    engine::SceneEditResult set_scene_slot(engine::SceneId scene, std::size_t track, engine::ClipId clip);
    // The cell strip's clip options: SHARE COPY / LINKED and the clip's
    // launch quantize (an edit from the cell: copy-on-edit, 0098).
    bool set_clip_linked_of(engine::ClipId clip, bool linked);
    engine::ClipEditResult set_cell_quantize(engine::SceneId scene, std::size_t track, engine::LaunchQuantize quantize);
    // A clip in the store, not launched (SCENES' clip list, the scenes demo,
    // tests): a step of the set's UNDO ("NEW CLIP_004", issue #460).
    engine::ClipId create_clip(engine::ClipContents contents);
    // Debug (--demo-scenes): changes the polled scenes view (track clips and
    // the launch state without an audio device taking the launches).
    using ScenesOverlay = std::function<void(ScenesView& view)>;
    void set_scenes_overlay(ScenesOverlay overlay) { scenes_overlay_ = std::move(overlay); }

    // Issue #146 (the SONG CHAIN strip, ADR 0170, 0171): the chain's steps
    // and LOOP as the engine's store has them, each with its length in bars
    // (one pass: its own, or its scene's, AUTO now; 0 for a scene that is
    // gone), polled every update(): copied when the store's version moves or
    // the scenes changed (an AUTO length). dirty_chain when any of it
    // changes; the position is ViewState::chain (the chain_position events).
    // Commands go to the engine's chain calls (the command queue) on this
    // thread.
    struct ChainStepRow {
        engine::ChainStep step;
        std::uint32_t bars = 0; // one pass
        friend bool operator==(const ChainStepRow&, const ChainStepRow&) = default;
    };
    struct ChainView {
        std::vector<ChainStepRow> steps; // in playing order
        bool loop = false;
        std::uint64_t version = 0;       // the store's
        [[nodiscard]] bool empty() const noexcept { return steps.empty(); }
    };
    [[nodiscard]] const ChainView& chain() const noexcept { return chain_; }
    // Issue #339: the chain's bar lines in time, at its scenes' tempos, from
    // the set's (Engine::chain_timeline); `count` of its steps from `first`
    // on, starting at the tempo the ones before leave; and a scene alone.
    [[nodiscard]] double set_tempo_bpm() const noexcept { return engine_.set_tempo_bpm(); } // the set's
    [[nodiscard]] engine::SongTimeline chain_timeline() const { return engine_.chain_timeline(); }
    [[nodiscard]] engine::SongTimeline chain_timeline(std::size_t first, std::size_t count) const;
    [[nodiscard]] engine::SongTimeline scene_timeline(engine::SceneId scene, std::uint32_t bars) const;
    // Issue #148: how many steps name the scene (Engine::chain_steps_of; the
    // launch column's IN CHAIN ×N).
    [[nodiscard]] std::size_t chain_steps_of(engine::SceneId scene) const noexcept;
    // ▶ CHAIN (from a step: past the end, nothing), a jump on the next bar
    // line (while it plays), NEXT / PREVIOUS, RESUME (while HELD), LOOP.
    bool play_chain(std::size_t from_step = 0);
    bool chain_jump(std::size_t step);
    bool chain_next();
    bool chain_previous();
    bool chain_resume();
    bool set_chain_loop(bool loop);
    // A step after the last one (+ CHAIN, the + SCENE picker, the demo).
    engine::ChainEditResult append_chain_step(engine::SceneId scene,
                                              std::uint32_t length = engine::ChainStep::default_length,
                                              std::uint32_t repeat = 1);
    // Issue #147 (editing at 400): the engine's chain edits, the view's
    // chain copied again at once. Issue #460: each a step of the set's UNDO
    // ("+ STEP 03 SCENE_002", "STEP 03 LENGTH", "CHAIN LOOP ON"); a drag of
    // a step's length or repeat, or a run of moves, folds into one.
    engine::ChainEditResult insert_chain_step(std::size_t at, engine::SceneId scene);
    engine::ChainEditResult move_chain_step(std::size_t index, std::size_t to);
    engine::ChainEditResult set_chain_step_scene(std::size_t index, engine::SceneId scene);
    engine::ChainEditResult set_chain_step_length(std::size_t index, std::uint32_t length,
                                                  bool continues_gesture = false);
    engine::ChainEditResult set_chain_step_repeat(std::size_t index, std::uint32_t repeat,
                                                  bool continues_gesture = false);
    engine::ChainEditResult duplicate_chain_step(std::size_t index);
    engine::ChainEditResult delete_chain_step(std::size_t index);

    // Debug (--demo-tracks): runs after every update() on the state, to show
    // the row's states without a set to play.
    using StateOverlay = std::function<void(ViewState& state, double now_ms)>;
    void set_state_overlay(StateOverlay overlay) { overlay_ = std::move(overlay); }

    // Issue #140 (SETS): another set replaced this one (Engine::restore_set).
    // What the view model keeps from the old set goes (the clip the CLIP BAR
    // kept from another track, a launch waiting to be taken); everything is
    // polled again at the next update().
    void set_opened();

    // Set-wide UNDO / REDO (issue #451, ADR 0477; set_history.hpp): the open
    // set's one stack. Each set edit here is a transaction on it (the areas
    // not moved yet: see set_changes_not_yet_steps); update() ticks it (an
    // idle run closes, a waiting undo is tried again, the guard runs). The
    // app attaches the TRACKS row and the spectrum overlay, the pointer
    // probe, and calls history().opened() when a set opens.
    [[nodiscard]] SetHistory& history() noexcept { return history_; }
    [[nodiscard]] const SetHistory& history() const noexcept { return history_; }

    // Frame statistics: events drained by the last update().
    [[nodiscard]] std::size_t last_drained() const noexcept { return last_drained_; }

    // Issue #224 (ADR 0249, 0262): the SPECTRUM's taps over the engine. A
    // view wants a point while it shows it (spectrum().want / unwant) and
    // draws spectrum().find(point, track); update() polls them about 30
    // times a second (dirty_spectrum when a curve moved).
    [[nodiscard]] SpectrumTaps& spectrum() noexcept { return spectrum_; }
    [[nodiscard]] const SpectrumTaps& spectrum() const noexcept { return spectrum_; }
    // Debug (--demo-spectrum, issue #225): the taps read a made-up mix
    // (DemoAnalysisTaps, spectrum_demo.hpp) instead of the engine's. Call it
    // before any view wants a point (it lets go of every want).
    void use_demo_spectrum();
    [[nodiscard]] bool demo_spectrum() const noexcept { return spectrum_switch_.switched(); }
    // Debug (--demo-device, issue #384): a made-up open device's CPU load
    // (demo_device.hpp). Each update() folds one callback's load, and the
    // CPU history starts full (a minute of it), so the readout and its
    // history look as they do while playing.
    void use_demo_device();
    [[nodiscard]] bool demo_device() const noexcept { return demo_device_; }

private:
    bool demo_device_ = false;
    // Issue #172: Engine::reset_track, shown in state() at once.
    void reset_track(std::size_t track);
    // The selected track's take lengths (issue #81) into state().take_length.
    std::uint32_t poll_take_length();
    std::uint32_t poll_shape();
    std::uint32_t poll_keys();
    // Issue #455: what the TRACKS row shows of a track's sound (has one, OSC,
    // keymap, SPEECH), from its zone.
    void show_track_sound(std::size_t track, const engine::SamplerZone& zone);
    std::uint32_t poll_stretch(); // issue #189
    // The selected track's root for a sound without a source (issue #83).
    std::uint32_t given_root();
    ShapeZone shape_;
    // Issue #169: sound A's oscillator wave per track, from the zone (copied
    // only when its serial moved).
    engine::OscWave poll_osc_wave(std::size_t track);
    std::array<std::uint64_t, max_tracks> osc_serial_{};
    std::array<engine::OscWave, max_tracks> osc_wave_{};
    std::array<bool, max_tracks> osc_polled_{};
    // Issue #199: and whether A is a keymap (polled with it).
    std::array<bool, max_tracks> keymap_{};
    std::array<bool, max_tracks> speech_{}; // issue #353: and whether it is SPEECH
    // The selected track's MIDI FX chain (issue #84).
    std::uint32_t poll_midi_fx();
    void midi_fx_changed(std::size_t track);
    void pack_midi_fx(std::size_t track);
    MidiFxView midi_fx_;
    // The selected track's channel (issue #86).
    std::uint32_t poll_track_fx();
    void track_fx_changed(std::size_t track);
    TrackFxView track_fx_;
    // The MASTER tab (issue #87).
    std::uint32_t poll_master_tab();
    void master_changed();
    MasterTabView master_tab_;
    MasterOverlay master_overlay_;
    // The MODULATORS tab (issue #120).
    std::uint32_t poll_modulators(double now_ms);
    std::uint32_t poll_bank();
    ModulatorsView modulators_;
    ModulatorsOverlay modulators_overlay_;
    // The SCENES view (issue #88).
    std::uint32_t poll_scenes(double now_ms);
    void refresh_scenes();
    void reread_scenes(); // issue #460: the scenes, their clips and the chain read again
    void refresh_scene_clips();
    [[nodiscard]] SceneClip scene_clip_of(engine::ClipId id, const engine::Clip& clip, std::size_t uses) const;
    ScenesView scenes_;
    ScenesOverlay scenes_overlay_;
    double scene_clips_poll_ms_ = -1.0;
    bool scenes_polled_ = false;
    // The SONG CHAIN (issue #146).
    std::uint32_t poll_chain(bool scenes_changed);
    void refresh_chain();
    ChainView chain_;
    std::uint32_t chain_scenes_ = 0; // the scenes' generation its lengths were read at
    bool chain_polled_ = false;
    // The CLIP BAR's clip (issue #85).
    std::uint32_t poll_clip_bar(double now_ms, bool force);
    void after_clip_edit(const engine::ClipEditResult& result);
    void launched(engine::ClipId clip, double now_ms);
    // Issue #459: a clip step's label ("TAP G3 1.3 CLIP_001") and merge key
    // (a gesture's edits share one: a drag is one step).
    [[nodiscard]] std::string clip_step_label(std::string_view what, engine::ClipId clip) const;
    std::uint64_t clip_gesture_key(bool continues_gesture) noexcept;
    // Issue #459: a ● REC pass that changed its clip, a step when it lands.
    void pass_landed(const engine::RecordResult& pass);
    std::uint64_t clip_gesture_ = 0;
    ClipBarView clip_bar_;
    ClipBarOverlay clip_bar_overlay_;
    std::vector<engine::RecordResult> passes_;
    double usage_poll_ms_ = -1.0;
    double heard_poll_ms_ = -1.0;
    // A launch sent but not yet taken by the audio thread: shown meanwhile.
    std::size_t launched_track_ = ~std::size_t{0};
    engine::ClipId launched_clip_ = engine::no_clip;
    double launched_ms_ = 0.0;

    engine::Engine& engine_;
    TrimAudition audition_; // issue #106
    CommandSink send_;
    EventTap tap_;
    StateOverlay overlay_;
    ViewState state_;
    double last_ms_ = -1.0;
    double cpu_window_start_ms_ = -1.0;
    double sound_poll_ms_ = -1.0;
    std::size_t last_drained_ = 0;
    std::uint32_t pending_dirty_ = 0; // from commands between updates
    // Dropouts (issues #79, #319): the counted ones, and the overruns plus
    // xruns seen so far (counted or not). Both only rise.
    std::uint64_t dropouts_ = 0;
    std::uint64_t dropouts_seen_ = 0;
    bool device_warming_ = true;         // the device's first second with callbacks
    double device_warm_start_ms_ = -1.0; // -1: no callback yet
    std::uint64_t device_start_ = 0;
    bool have_xruns_ = false;
    int last_xruns_ = 0;
    EngineAnalysisTaps spectrum_source_; // issue #224
    // Issue #225: the taps read through the switch: the engine's, or (debug)
    // the demo's. Both outlive spectrum_ (it drops its taps through them).
    std::unique_ptr<AnalysisTapSource> spectrum_demo_;
    AnalysisTapSwitch spectrum_switch_;
    SpectrumTaps spectrum_;
    // Issue #451: the set's undo stack, and what an undo or redo refreshes.
    SetHistory history_;
    void applied(const UndoScope& scope);
};

} // namespace pun::ui
