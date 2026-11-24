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
#include <pun/ui/view_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

namespace pun::engine {
class Engine;
}

namespace pun::ui {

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
    bool set_tempo(double bpm);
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
    // polled by the app from the device adapter; and a tap on the CPU readout.
    void report_xruns(int total);
    void clear_cpu_alarm();

    // Issue #80 (the TRACKS row), by engine track. Engine settings, shown in
    // state() at once (and polled four times a second, as anything else may
    // change them too). False for a track out of range.
    bool set_track_mute(std::size_t track, bool on);
    bool set_track_source(std::size_t track, const engine::TrackSource& source);
    bool set_track_monitor(std::size_t track, bool on);
    // Stops the track's clip at once (a deleted track).
    bool stop_track_clip(std::size_t track);
    // Issue #92: deletes the track from the engine's side: its clip stops,
    // it unmutes, its monitor goes off, its source to none and its sound is
    // cleared (Engine::clear_track_sound; the master and other tracks stay),
    // so + ADD taking the engine track again gets an empty track. Shown in
    // state() at once. False for a track out of range.
    bool delete_track(std::size_t track);
    // The device's active input channels (-1: no device), polled by the app.
    void report_input_channels(int channels);
    // Issue #81 (SOUND IN), by engine track. STOP: a stop_take command
    // through the sink (arms; armed, keeps at once). The take length: an
    // engine setting (refused with its reason when it does not fit), shown
    // in state().take_length at once. False / refused for a track out of
    // range.
    bool press_stop(std::size_t track, engine::SoundSlot into = engine::SoundSlot::a); // B: STOP INTO B (#83)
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
    struct ShapeZone {
        std::size_t track = ~std::size_t{0};
        bool has_zone = false;
        engine::SamplerZone zone;
        std::uint64_t serial = 0;
        std::array<ShapeKey, 2> keys{};
    };
    [[nodiscard]] const ShapeZone& shape() const noexcept { return shape_; }
    bool publish_zone(std::size_t track, const engine::SamplerZone& zone);
    // Issue #83: the zone last published for any track (a copy; nullopt for
    // none), e.g. to put a loaded sound into its B.
    [[nodiscard]] std::optional<engine::SamplerZone> track_zone(std::size_t track) const;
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
    // engine's TRACK FX, compressor, channel, send and CUE calls on this
    // thread, and show in track_fx() at once. Slots never move (0060): an
    // effect goes into the slot asked for. False when the engine refused (a
    // track or slot out of range, an empty slot, NaN).
    struct TrackFxView {
        std::size_t track = ~std::size_t{0};
        engine::FxChainStatus chain;
        engine::TrackCompressorStatus comp;
        engine::Engine::TrackChannelStatus channel;
        engine::TrackSendsStatus sends;
        bool cue = false;
        bool cue_live = false;        // the cue pair is live (else a cued track stays on MAIN, 0093)
        engine::ReturnDelayStatus delay; // where the sends go (400)
        engine::ReturnReverbStatus reverb;
        double sample_rate = 48000.0;
    };
    [[nodiscard]] const TrackFxView& track_fx() const noexcept { return track_fx_; }
    // Any track's (a mapping pinned to a track).
    [[nodiscard]] TrackFxView track_fx_of(std::size_t track) const;
    bool set_track_fx(std::size_t track, std::size_t slot, engine::EffectType type); // add or replace
    bool remove_track_fx(std::size_t track, std::size_t slot);
    bool duplicate_track_fx(std::size_t track, std::size_t slot);
    bool move_track_fx(std::size_t track, std::size_t slot, int direction);
    bool set_track_fx_on(std::size_t track, std::size_t slot, bool on);
    bool set_track_fx_mix(std::size_t track, std::size_t slot, float mix);
    bool set_track_fx_param(std::size_t track, std::size_t slot, std::size_t index, float value);
    bool set_track_fx_bypass(std::size_t track, bool on);
    bool set_track_comp_on(std::size_t track, bool on);
    bool set_track_comp_auto(std::size_t track, bool on);
    bool set_track_comp_param(std::size_t track, engine::CompParam param, float value);
    bool set_track_level(std::size_t track, float db);
    bool set_track_pan(std::size_t track, float pan);
    bool set_track_cue(std::size_t track, bool on);
    bool set_track_send(std::size_t track, std::size_t send, float db);
    bool set_track_send_tap(std::size_t track, std::size_t send, engine::SendTap tap);
    // The CLIP block (0060): lit until tapped.
    void clear_track_clip(std::size_t track);

    // Issue #87 (the MASTER tab, ADR 0066): the returns (DELAY, REVERB, their
    // Return levels), the master COMP ▸ LIMIT, the master fader, CUE (the
    // pair live, CUE MIX, CUE level, the tracks on cue) and which tracks feed
    // each return, polled every update() (atomics; dirty_master_tab when any
    // of it changes). Edits go to the engine's calls on this thread and show
    // in master_tab() at once. False when the engine refused (NaN, out of
    // range).
    struct MasterTabView {
        engine::ReturnDelayStatus delay;
        engine::ReturnReverbStatus reverb;
        std::array<float, 2> return_db{};   // Return A, B: -inf..+6 dB
        engine::TrackCompressorStatus comp; // the master COMP
        engine::MasterLimiterStatus limit;
        float level_db = 0.0f;              // the master fader: -inf..0 dB
        bool cue_live = false;              // the cue pair is live (0093)
        float cue_mix = 0.3f;               // MAIN's share of the cue output
        float cue_level_db = 0.0f;
        std::array<bool, max_tracks> cue{}; // the tracks on cue
        // Bit t: track t sends into return A / B (an amount above -inf, not
        // muted, not held by CUE).
        std::array<std::uint32_t, 2> feeds{};
        std::size_t track_count = 0;
        double sample_rate = 48000.0;
        bool panic_holding = false;         // PANIC HOLD's fade runs
    };
    [[nodiscard]] const MasterTabView& master_tab() const noexcept { return master_tab_; }
    bool set_return_delay_on(bool on);
    bool set_return_delay_param(engine::DelayParam param, float value);
    bool set_return_reverb_on(bool on);
    bool set_return_reverb_param(engine::ReverbParam param, float value);
    bool set_return_level(std::size_t ret, float db);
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
    // Debug (--demo-master): changes the polled view (a live cue pair
    // without a 4-output device).
    using MasterOverlay = std::function<void(MasterTabView& view)>;
    void set_master_overlay(MasterOverlay overlay) { master_overlay_ = std::move(overlay); }

    // Issue #85 (the CLIP BAR, ADR 0056): the clip the bar shows for the
    // selected track and what goes with it, polled every update() (the
    // track's clip through its seqlock, the store's current version, the
    // history's counts, REC's phase; the uses four times a second and on a
    // change, the notes heard ten times a second); dirty_clip_bar when any
    // of it changes.
    //   - The clip: the track's current one (playing, else waiting; a launch
    //     sent but not yet taken counts). A track with none keeps the clip
    //     shown before (it stays with you when you change track: `kept`);
    //     an edit of it then goes into a copy (0075) the bar follows.
    //   - `heard`: what + ADD LAST would add now (its window and placement,
    //     0068), less what the clip has: the dashed cells.
    // ViewModel::update() also runs Engine::update_recording() (● REC's
    // passes go into their clips as they loop); finished_passes() gives
    // the passes the last update() finished.
    struct ClipBarView {
        std::size_t track = ~std::size_t{0};
        engine::TrackClip on_track;           // the track's clip (with repoints in flight)
        engine::ClipId clip = engine::no_clip; // the clip shown
        bool kept = false;                    // not on this track: it stayed from the track before
        std::shared_ptr<const engine::Clip> shown;
        engine::ClipUsage usage;
        std::size_t undo = 0;                 // steps in the clip's history (0072)
        std::size_t redo = 0;
        bool locked = false;                  // a REC pass is armed or recording into it: edits refused
        engine::RecStatus rec;                // the track's REC phase
        std::vector<engine::ClipNote> heard;  // played in the last clip length, not in the clip (clip ticks)
    };
    [[nodiscard]] const ClipBarView& clip_bar() const noexcept { return clip_bar_; }
    [[nodiscard]] const std::vector<engine::RecordResult>& finished_passes() const noexcept { return passes_; }
    // Edits of the shown clip from the selected track (a copy when it is
    // used elsewhere and not LINKED; the bar follows the result's clip).
    engine::ClipEditResult edit_clip(const engine::ClipEdit& edit, bool continues_gesture = false);
    engine::ClipEditResult edit_clip_contents(engine::ClipContents contents, bool continues_gesture = false);
    engine::ClipEditResult undo_clip();
    engine::ClipEditResult redo_clip();
    // + ADD LAST on the selected track; a clip it makes is launched there
    // (at the project's quantize).
    engine::AddLastResult add_last();
    // ● REC on the selected track (options for the press that arms).
    bool press_rec(const engine::RecordOptions& options);
    // The shown clip launched on the selected track at its quantize (0065),
    // or the track's clip stopped at it.
    bool launch_clip();
    bool stop_clip();
    // NEW: an empty clip (1 bar, 1/16) launched on the selected track; a
    // RECENT CLIPS load: `contents` as a new clip, launched. The id (no_clip:
    // refused).
    engine::ClipId new_clip();
    engine::ClipId add_clip(engine::ClipContents contents);
    bool set_clip_linked(bool linked);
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

    // Debug (--demo-tracks): runs after every update() on the state, to show
    // the row's states without a set to play.
    using StateOverlay = std::function<void(ViewState& state, double now_ms)>;
    void set_state_overlay(StateOverlay overlay) { overlay_ = std::move(overlay); }

    // Frame statistics: events drained by the last update().
    [[nodiscard]] std::size_t last_drained() const noexcept { return last_drained_; }

private:
    // The selected track's take lengths (issue #81) into state().take_length.
    std::uint32_t poll_take_length();
    std::uint32_t poll_shape();
    std::uint32_t poll_keys();
    // The selected track's root for a sound without a source (issue #83).
    std::uint32_t given_root();
    ShapeZone shape_;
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
    // The CLIP BAR's clip (issue #85).
    std::uint32_t poll_clip_bar(double now_ms, bool force);
    void after_clip_edit(const engine::ClipEditResult& result);
    void launched(engine::ClipId clip, double now_ms);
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
    CommandSink send_;
    EventTap tap_;
    StateOverlay overlay_;
    ViewState state_;
    double last_ms_ = -1.0;
    double cpu_window_start_ms_ = -1.0;
    double sound_poll_ms_ = -1.0;
    std::size_t last_drained_ = 0;
    std::uint32_t pending_dirty_ = 0; // from commands between updates
    std::uint64_t overruns_base_ = 0;
    std::uint64_t callback_seconds_ = 0; // full seconds that had callbacks
    bool have_xruns_ = false;
    int last_xruns_ = 0;
};

} // namespace pun::ui
