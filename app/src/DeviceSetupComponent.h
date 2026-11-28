// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The device setup and diagnostics window's content (issues #5, #6). A plain
// utility window, not product UI: JUCE's device selector (driver type,
// devices, rate, buffer size, input and output channels), the reported
// latency, the engine's CPU load, an input level meter, the MIDI inputs
// and what the computer keyboard plays, and minimal shape controls for the
// test sound (issue #11: S, E, speed or duration, the readouts) and its
// root (issue #12: readout, - / +, fine, SET ROOT), and a track's source,
// monitor switch and source level (issue #13), and the tempo with a
// bar.beat readout of the bar grid (issue #19), and STOP with the take
// length and an armed / countdown readout (issue #14), and the last write
// of a kept take to the library folder (issue #15), and RECENT SOUNDS: every
// kept take, newest first; picking a row loads it (issue #20), and OPEN
// FILE... and dropping a WAV, AIFF or FLAC onto the window (issue #21), and
// LAUNCH CLIP / STOP CLIP: a hard-coded test clip on the selected track,
// launched and stopped at the project's launch quantize (bar, beat or now;
// blinking while pending, issue #33), with its step and sounding notes
// (issue #32), and + ADD LAST (issue #35), and a step grid of the current
// clip with undo / redo (issue #37), and KEEP and RECENT CLIPS (issue #38).
// Message thread only. It no longer drains the engine's events itself: the
// app's view model does (the queue's single consumer) and passes each one
// to handle_event() (issue #76). The app polls the device adapter.

#include <pun/engine/engine.hpp>
#include <pun/platform/audio_device_adapter.hpp>
#include <pun/platform/input_manager.hpp>
#include <pun/platform/recent_sounds.hpp>
#include <pun/platform/sound_file.hpp>
#include <pun/platform/take_library.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/trim_snap.hpp>

#include "RecentClipsComponent.h"
#include "StepGridComponent.h"

#include <juce_audio_utils/juce_audio_utils.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace pun::app {

// Running figures from the engine's events, for the readout and the log.
struct EngineReadout {
    static constexpr std::size_t max_meter_channels = 32;
    std::array<float, max_meter_channels> input_peak{}; // decaying display level per input channel
    std::array<float, max_meter_channels> input_max{};  // largest peak since the last reset
    float cpu_last = 0.0f;
    float cpu_peak_window = 0.0f; // largest load in the current one-second window
    float cpu_peak_shown = 0.0f;  // the previous window's largest
    float cpu_peak_ever = 0.0f;
    std::uint32_t voices = 0;
    std::uint32_t voices_max = 0;
    std::uint64_t input_events = 0;
    std::uint64_t cpu_events = 0;
    static constexpr std::size_t max_tracks = 32;
    std::array<std::array<float, 2>, max_tracks> track_peak{}; // decaying display level per track (L, R)
    // Track channels (issue #41), from meter events: decaying output peak per
    // track and of MAIN (L, R); MAIN went above 0 dBFS since the last tap.
    std::array<std::array<float, 2>, max_tracks> out_peak{};
    std::array<float, 2> main_peak{};
    std::array<float, 2> cue_peak{}; // the CUE output (issue #52)
    // Per FX slot of each track (issue #62): decaying output peak after Mix (L, R).
    std::array<std::array<std::array<float, 2>, 4>, max_tracks> fx_peak{};
    // Per track compressor (issue #47): the gain reduction (dB) of the last
    // meter window, from its GR events.
    std::array<float, max_tracks> comp_gr{};
    // Return buses A and B (issue #48), from meter events: decaying output
    // peak after the Return level (L, R).
    std::array<std::array<float, 2>, 2> return_peak{};
    // MASTER (issue #51): the master compressor's and the limiter's gain
    // reduction (dB) of the last meter window.
    float master_comp_gr = 0.0f;
    float limit_gr = 0.0f;
    bool main_clip = false;
    // STOP per track (issue #14), from take_armed and take events.
    struct Take {
        bool armed = false;
        std::uint32_t beats_left = 0;
        std::uint32_t bars = 0;
        juce::String last; // the last result, e.g. "KEPT 4 BARS"
    };
    std::array<Take, max_tracks> take{};
    // The clip each track plays (issue #32), from clip_step and clip_note events.
    struct ClipShown {
        bool playing = false;
        std::uint32_t step = 0;
        std::uint32_t steps = 0;
        std::array<bool, 128> sounding{};
        bool pending = false;      // a launch or stop waits for its quantize point (issue #33)
        bool pending_stop = false; // ... a stop
    };
    std::array<ClipShown, max_tracks> clip{};
};

class InputMeter final : public juce::Component {
public:
    void set_levels(const std::array<float, EngineReadout::max_meter_channels>& levels, juce::StringArray names);
    void paint(juce::Graphics& g) override;

private:
    std::array<float, EngineReadout::max_meter_channels> levels_{};
    juce::StringArray names_;
};

class DeviceSetupComponent final : public juce::Component,
                                   public juce::FileDragAndDropTarget,
                                   private juce::Timer,
                                   private juce::ListBoxModel {
public:
    DeviceSetupComponent(engine::Engine& engine, platform::AudioDeviceAdapter& adapter,
                         platform::InputManager& inputs, platform::TakeLibrary* library = nullptr,
                         platform::RecentSounds* recent = nullptr, platform::ClipLibrary* clips = nullptr);
    ~DeviceSetupComponent() override;

    void resized() override;

    [[nodiscard]] const EngineReadout& readout() const noexcept { return readout_; }

    // Called after each timer tick with the readout (for the app's log).
    std::function<void()> on_tick;

    // Called once, the first time the window paints (for the startup timings).
    std::function<void()> on_first_paint;

    void paint(juce::Graphics& g) override;

    // juce::FileDragAndDropTarget: a sound file dropped onto the window loads (issue #21).
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void paintOverChildren(juce::Graphics& g) override;

    // Shows the adapter's status now (the device changed, or opening moved on).
    void refresh_status() { update_status(); }

    // One engine event, in queue order (from the view model's event tap).
    void handle_event(const engine::Event& e);

private:
    void timerCallback() override;
    void update_status();
    void update_play_text();
    void apply_shape();
    void update_shape_text();
    void set_direction(engine::PlayDirection direction);
    void apply_loop();
    void update_loop_controls();
    void reset_loop(); // a new sound: loop off, P-P back to FWD
    void apply_tape();
    void update_tape_text();
    // Amp ADSR (issue #18): A, D, R in ms, S 0-1; live while notes sound.
    void apply_amp();
    // Filter (issue #24): type, cutoff Hz, reso 0-1, env octaves; live.
    void apply_filter();
    void update_root_text();
    void update_track_controls();
    void apply_track_source();
    void update_track_text();
    void update_channel_text(); // issue #41
    void apply_tempo();
    void update_grid_text();
    void update_take_controls();
    void update_take_text();
    void take_kept(std::size_t track);
    void update_recent();
    void sound_loaded(const platform::LoadedSound& loaded);
    void open_file();
    void load_file(const juce::File& file);
    // The device rate moved away from a loaded sound, A or B (issue #27):
    // convert it again from its original.
    void check_rate();
    void check_rate(engine::SoundSlot slot);
    void sound_reconverted(engine::SoundSlot slot, const platform::LoadedSound& converted);
    // A/B dual sample (issue #17), minimal: STOP INTO B, the next load into
    // B, the A/B balance, B's note offset, and B's S and E (source frames,
    // on B's snap unless Free; B's time keeps the setting it came with).
    // The shape, root and loop controls above edit A.
    void apply_b();
    void update_b_text();
    void take_kept_into_b(std::size_t track, const engine::TakeInfo& info);
    void sound_loaded_into_b(const platform::LoadedSound& loaded);

    // juce::ListBoxModel: the RECENT SOUNDS rows.
    int getNumRows() override;
    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected) override;
    void listBoxItemClicked(int row, const juce::MouseEvent&) override;

    engine::Engine& engine_;
    platform::AudioDeviceAdapter& adapter_;
    platform::InputManager& inputs_;
    platform::TakeLibrary* library_; // may be null
    EngineReadout readout_;
    double window_start_ms_ = 0.0;
    bool painted_ = false;

    juce::AudioDeviceSelectorComponent selector_;
    juce::Label status_;
    InputMeter meter_;
    juce::Label play_;

    // Shape (issue #11): the test sound kept whole as the zone's source.
    // Each track has its own instrument (issue #29): the controls edit the
    // selected track's (the track picker), which sound_ points to.
    std::array<engine::ProjectSnapshot, EngineReadout::max_tracks> sounds_;
    engine::ProjectSnapshot* sound_ = &sounds_[0];
    std::size_t instrument_ = 0; // the selected track
    void select_instrument(std::size_t track);
    juce::Label shape_title_;
    juce::TextEditor start_;
    juce::TextEditor end_;
    juce::ComboBox time_mode_;
    juce::TextEditor time_value_;
    juce::Label shape_readout_;

    // Root (issue #12).
    juce::Label root_readout_;
    juce::TextButton root_down_{"-"};
    juce::TextButton root_up_{"+"};
    juce::Label fine_label_;
    juce::TextEditor fine_;
    juce::TextButton set_root_{"SET ROOT"};

    // Track (issue #13): one track at a time; source, monitor, level.
    juce::ComboBox track_;
    juce::ComboBox source_;
    juce::ToggleButton monitor_{"Monitor"};
    juce::Label track_readout_;
    juce::StringArray source_inputs_; // the input names the source list was built from
    // Track channel (issue #41): Level, Pan and MUTE of the selected track,
    // its output meter and MAIN's.
    juce::Label level_label_;
    juce::Slider level_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::Label pan_label_;
    juce::Slider pan_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::ToggleButton mute_{"MUTE"};
    juce::TextButton channel_readout_; // tap: clears CLIP
    // TRACK FX (issue #42): the selected track's 4 slots (an empty one adds
    // the test effect; a filled one toggles ON / OFF; right-click removes)
    // and the chain's BYPASS.
    juce::Label fx_label_;
    juce::TextButton fx_slots_[4];
    juce::ToggleButton fx_bypass_{"BYPASS"};
    juce::Label fx_meters_[4]; // per slot: its output peak in dB, red above 0 dB (issue #62)
    void update_fx_meter_text();
    void update_fx_controls();
    // MIDI FX (issue #54): the selected track's 4 MIDI FX slots (an empty
    // one adds the test effect; a filled one toggles ON / OFF; right-click
    // removes) and the chain's BYPASS.
    juce::Label midi_fx_label_;
    juce::TextButton midi_fx_slots_[4];
    juce::ToggleButton midi_fx_bypass_{"BYPASS"};
    void update_midi_fx_controls();
    // ARP (issue #55): + ADD offers ARP or TEST; the row below edits the
    // last MIDI FX slot clicked or added, when it holds an arp: Mode, Rate,
    // Octaves, Gate, Swing, LATCH, and the step it plays now.
    std::size_t midi_fx_edit_slot_ = 0;
    juce::Label arp_label_;
    juce::ComboBox arp_mode_;
    juce::ComboBox arp_rate_;
    juce::ComboBox arp_octaves_;
    juce::Slider arp_gate_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::Slider arp_swing_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::ToggleButton arp_latch_{"LATCH"};
    juce::Label arp_step_;
    void set_edited_midi_fx_param(std::size_t index, float value);
    void update_arp_controls();
    // CHORD (issue #56): the edited MIDI FX slot's chorder: Shape,
    // Inversion, Voicing, Strum (ms, or a synced note), DOWN, Vel Tilt, and
    // CAPTURE (armed until the next chord played becomes CUSTOM).
    juce::Label chord_label_;
    juce::ComboBox chord_shape_;
    juce::ComboBox chord_inversion_;
    juce::ComboBox chord_voicing_;
    juce::Slider chord_strum_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::ComboBox chord_sync_;
    juce::ToggleButton chord_down_{"DOWN"};
    juce::Slider chord_tilt_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::ToggleButton chord_capture_{"CAPTURE"};
    void update_chord_controls();
    // OFFSET (issue #57): the edited MIDI FX slot's offset: semitones, the
    // SEMITONES / OCTAVES mode, and nudges -1 / +1 / 0 (an octave in OCTAVES).
    juce::Label offset_label_;
    juce::Slider offset_amount_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::ComboBox offset_mode_;
    juce::TextButton offset_down_{"-1"};
    juce::TextButton offset_up_{"+1"};
    juce::TextButton offset_zero_{"0"};
    void nudge_offset(int direction);
    void update_offset_controls();
    // TREMOLO (issue #43): + ADD offers TEST or TREMOLO; the row below edits
    // the last slot clicked or added, when it holds a tremolo: rate (synced
    // divisions or FREE), Hz, Depth, Shape, Stereo phase, Mix, On Scene
    // Launch, and RESTART (what a scene launch will do).
    std::size_t fx_edit_slot_ = 0;
    juce::Label trem_label_;
    juce::ComboBox trem_rate_;
    juce::Slider trem_hz_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::Slider trem_depth_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::ComboBox trem_shape_;
    juce::Slider trem_stereo_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::Slider trem_mix_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::ToggleButton trem_launch_{"On Launch"};
    juce::TextButton trem_restart_{"RESTART"};
    void set_edited_fx_param(std::size_t index, float value);
    void update_tremolo_controls();
    // DISTORTION (issue #44): + ADD offers it too; this row edits the same
    // slot when it holds a distortion: Drive, Tone, Type, Auto Gain, Output,
    // Mix.
    juce::Label dist_label_;
    juce::Slider dist_drive_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::Slider dist_tone_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::ComboBox dist_type_;
    juce::ToggleButton dist_auto_{"Auto Gain"};
    juce::Slider dist_output_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::Slider dist_mix_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    void update_distortion_controls();
    // BITCRUSHER (issue #45): + ADD offers it too; this row edits the same
    // slot when it holds a bitcrusher: Bits, Downsample, Dither, Mix.
    juce::Label crush_label_;
    juce::Slider crush_bits_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::Slider crush_down_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::ToggleButton crush_dither_{"Dither"};
    juce::Slider crush_mix_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    void update_bitcrusher_controls();
    // FILTER (issue #46): + ADD offers it too; this row edits the same slot
    // when it holds a filter: Mode, Cutoff, Reso, Slope, Mix.
    juce::Label filt_label_;
    juce::ComboBox filt_mode_;
    juce::Slider filt_cutoff_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::Slider filt_reso_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    juce::ComboBox filt_slope_;
    juce::Slider filt_mix_{juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight};
    void update_filter_controls();
    // COMP (issue #47, ADR 0067): the selected track's compressor at the
    // channel end: ON, AUTO makeup, Thresh, Ratio, Attack, Release, Makeup,
    // Knee, and its gain reduction.
    juce::ToggleButton comp_on_{"COMP"};
    juce::ToggleButton comp_auto_{"AUTO"};
    juce::Slider comp_params_[6]; // by engine::CompParam
    juce::Label comp_gr_;
    void update_comp_controls();
    void update_comp_gr_text();
    // SENDS (issue #48, ADR 0060, 0066): the selected track's send A (DELAY)
    // and B (REVERB) amounts with PRE (off: POST), the two Return levels
    // (-60 on a slider is -inf), and the returns' output peaks.
    juce::Label send_label_;
    juce::Slider send_amount_[2];
    juce::ToggleButton send_pre_[2];
    juce::Slider return_level_[2];
    juce::Label return_readout_;
    void update_send_controls();
    void update_return_text();
    // DELAY (issue #49, ADR 0066): return A's delay: ON, FREE (off: synced),
    // the synced division, the FREE time, Fdbk, HP, LP, Mix, PING (off: ST)
    // and Tail on Stop.
    juce::ToggleButton delay_on_{"DELAY"};
    juce::ToggleButton delay_free_{"FREE"};
    juce::ComboBox delay_division_;
    juce::Slider delay_params_[5]; // free_ms, feedback, hp_hz, lp_hz, mix
    juce::ToggleButton delay_ping_{"PING"};
    juce::ToggleButton delay_tail_{"TAIL"};
    void update_delay_controls();
    // REVERB (issue #50, ADR 0066): return B's reverb: ON, Size, Decay, Pre,
    // Damp, Width, FREEZE and Tail on Stop.
    juce::ToggleButton reverb_on_{"REVERB"};
    juce::Slider reverb_params_[5]; // size, decay, pre_delay, damp, width
    juce::ToggleButton reverb_freeze_{"FREEZE"};
    juce::ToggleButton reverb_tail_{"TAIL"};
    void update_reverb_controls();
    // MASTER (issue #51, ADR 0066): the master COMP (ON, AUTO, its six
    // parameters, GR) on one row; LIMIT (ON, Ceiling, Release, Lookahead,
    // TP), the master fader (cut only; -60 on the slider is -inf), the
    // latency and the limiter's GR, and CLIP (tap to clear) on the next.
    juce::ToggleButton mcomp_on_{"M.COMP"};
    juce::ToggleButton mcomp_auto_{"AUTO"};
    juce::Slider mcomp_params_[6]; // by engine::CompParam
    juce::Label mcomp_gr_;
    juce::ToggleButton limit_on_{"LIMIT"};
    juce::Slider limit_params_[3]; // by engine::LimitParam
    juce::ToggleButton limit_tp_{"TP"};
    juce::Slider master_level_;
    juce::Label limit_readout_;
    juce::TextButton clip_{"CLIP"};
    void update_master_controls();
    void update_master_text();
    // CUE (issue #52, ADR 0053, 0066): the cue pair (dimmed, NEEDS 4 OUTS,
    // on a smaller device), CUE MIX (MAIN's share), the CUE level and a
    // readout (the cued tracks, the CUE meter); the selected track's CUE
    // toggle sits by its MUTE.
    juce::ComboBox cue_pair_;
    juce::Slider cue_mix_;
    juce::Slider cue_level_;
    juce::Label cue_readout_;
    juce::ToggleButton cue_{"CUE"};
    // CLICK (issue #78): on/off, level, route (CUE / MAIN), count-in.
    juce::ToggleButton click_{"CLICK"};
    juce::Slider click_level_;
    juce::ComboBox click_route_;
    juce::ComboBox count_in_;
    int cue_outputs_seen_ = -1; // the device's outputs the pair list was built for
    void update_cue(const platform::DeviceStatus& s);
    // PANIC (issue #53, ADR 0066): PANIC on the press, HOLD after 1 s held
    // (lit while the HOLD fade runs); HOLD at once.
    juce::TextButton panic_{"PANIC"};
    juce::TextButton panic_hold_{"HOLD"};
    double panic_down_ms_ = 0.0;
    bool panic_held_sent_ = true;

    // Tempo and bar grid (issue #19).
    juce::Label tempo_label_;
    juce::TextEditor tempo_;
    juce::Label grid_readout_;
    // Transport (issue #30): PLAY starts on the grid's next bar line, STOP at once.
    juce::TextButton transport_play_{"PLAY"};
    juce::TextButton transport_stop_{"STOP"};
    // Clips (issue #32): the selected track plays a hard-coded test clip.
    juce::TextButton clip_play_{"LAUNCH CLIP"}; // quantized (issue #33)
    juce::TextButton clip_stop_{"STOP CLIP"};
    engine::ClipId test_clip_ = engine::no_clip;
    // The CLIP BAR's clip stays when the selected track has none (issue #39).
    mutable engine::ClipId last_shown_ = engine::no_clip;
    juce::ComboBox launch_quantize_; // the project's launch quantize (issue #33)
    // + ADD LAST (issue #35): keeps what was played over the last clip length into
    // the selected track's current clip, or a new clip of the chosen length.
    juce::TextButton add_last_{"+ ADD LAST"};
    juce::ComboBox add_last_bars_; // a new clip's length, in bars
    juce::String add_last_last_;   // what the last press did
    // ● REC (issue #36): records a pass into the selected track's clip (or a new
    // clip of the ADD LAST length): ODUB or REPL, quantized or not.
    juce::TextButton rec_{"REC"};
    juce::ComboBox rec_mode_;
    juce::ToggleButton rec_quantize_{"QUANTIZE"};
    juce::Label rec_readout_;
    std::array<std::uint32_t, EngineReadout::max_tracks> rec_beats_left_{}; // from rec_armed events
    juce::String rec_last_; // the last pass
    std::uint32_t rec_last_pass_ = 0; // its pass number (issue #85: the view model runs update_recording)

    // A minimal step grid of the selected track's current clip (else the test
    // clip), with undo / redo (issue #37).
    StepGridComponent step_grid_{engine_};
    void update_rec_text();
    // The clip the step grid shows: the selected track's current clip, else the test clip.
    [[nodiscard]] engine::ClipId shown_clip() const;
    // KEEP and RECENT CLIPS (issue #38): keeps the shown clip; a pick launches
    // a new copy on the selected track.
    RecentClipsComponent recent_clips_;

    // STOP (issue #14): for the selected track.
    juce::TextButton stop_{"STOP"};
    juce::ComboBox take_length_;
    juce::Label take_readout_;
    juce::Label library_readout_; // the last write to the take library (issue #15)
    juce::String take_refused_; // why the last length picked was refused (cleared at the next pick)

    // A/B (issue #17).
    juce::TextButton stop_b_{"STOP INTO B"};
    juce::ToggleButton load_into_b_{"Load into B"};
    juce::Label balance_label_;
    juce::TextEditor balance_;
    juce::Label b_offset_label_;
    juce::TextEditor b_offset_;
    juce::Label b_trim_label_;
    juce::TextEditor b_start_;
    juce::TextEditor b_end_;
    juce::Label b_readout_;
    engine::TrimSnap b_snap_ = engine::TrimSnap::free;

    // RECENT SOUNDS (issue #20): a plain scrolling list; a click loads the row.
    platform::RecentSounds* recent_; // may be null
    std::uint64_t recent_revision_ = ~std::uint64_t{0};
    std::vector<platform::RecentSound> recent_rows_; // as last read, newest first
    juce::Label recent_title_;
    juce::Label recent_status_; // LOADING / LOADED / a load error in red (cleared at the next pick)
    juce::ListBox recent_list_{"recent sounds"};

    // OPEN FILE... and drops (issue #21): read on the RECENT SOUNDS thread.
    juce::TextButton open_file_{"Open File..."};
    std::unique_ptr<juce::FileChooser> chooser_;
    bool dragging_file_ = false; // a sound file is over the window: outlined

    // The sound loaded into A or B (a recent take or a file), kept with its
    // original for a later device rate change (issue #27); not ok for the
    // test tone or a fresh take.
    struct LoadedSlot {
        platform::LoadedSound loaded;
        std::uint64_t take_id = 0;    // a reloaded take: its link to the library (issue #25)
        std::uint64_t generation = 0; // bumped when the slot gets another sound: older conversions are stale
        bool reconverting = false;
    };
    std::array<std::array<LoadedSlot, 2>, EngineReadout::max_tracks> loaded_slots_; // per track (issue #29)
    [[nodiscard]] LoadedSlot& loaded_slot(engine::SoundSlot slot) { return loaded_slot(instrument_, slot); }
    [[nodiscard]] LoadedSlot& loaded_slot(std::size_t track, engine::SoundSlot slot)
    {
        return loaded_slots_[track][static_cast<std::size_t>(slot)];
    }
    void replace_loaded(engine::SoundSlot slot, const platform::LoadedSound& loaded, std::uint64_t take_id);
    std::uint64_t load_serial_ = 0;  // a newer load or a take makes older load results stale

    // Where S and E land (ADR 0025): BAR for takes, ZERO-X for files; free
    // with the toggle (SHIFT while dragging, in the product UI).
    engine::TrimSnap snap_ = engine::TrimSnap::free;
    juce::ToggleButton free_snap_{"Free"};
    juce::TextButton direction_{"FWD"}; // FWD / REV (issue #16) / P-P (issue #22)

    // Loop (issue #22): on / off (on: the last bar of S..E), start and end in
    // source frames (snapped as S and E), X-Fade in ms; the readout names
    // what plays and why P-P is refused.
    juce::ToggleButton loop_{"Loop"};
    juce::TextEditor loop_start_;
    juce::TextEditor loop_end_;
    juce::Label crossfade_label_;
    juce::TextEditor crossfade_;
    juce::Label loop_readout_;
    juce::String direction_refused_; // why the last direction picked was refused (cleared at the next pick)

    // Tape length (issue #23): on / off, length and rewind in seconds; the
    // readout gives each sounding note's tape left, from the latest round of
    // voice_position events.
    juce::ToggleButton tape_{"Tape"};
    juce::TextButton tape_mode_{"RESTART"}; // RESTART / RESUME (issue #26)
    juce::Label tape_length_label_;
    juce::TextEditor tape_length_;
    juce::Label tape_rewind_label_;
    juce::TextEditor tape_rewind_;
    juce::Label tape_readout_;
    struct TapeLeft {
        std::uint8_t note = 0;
        std::uint16_t ms = 0;
    };
    std::array<TapeLeft, 255> tape_round_{}; // the round being received
    std::size_t tape_round_count_ = 0;
    juce::String tape_text_;                 // the last complete round, as shown

    // Amp ADSR (issue #18): attack, decay, release in ms; sustain 0-1.
    juce::Label amp_label_;
    juce::TextEditor amp_attack_;
    juce::TextEditor amp_decay_;
    juce::TextEditor amp_sustain_;
    juce::TextEditor amp_release_;
    juce::Label amp_readout_;

    // Filter (issue #24): OFF / LP / HP / BP (cycles), cutoff in Hz, reso 0-1,
    // env in octaves (-10..+10, follows the amp envelope).
    juce::Label filter_label_;
    juce::TextButton filter_type_{"OFF"};
    juce::TextEditor filter_cutoff_;
    juce::TextEditor filter_reso_;
    juce::TextEditor filter_env_;
    juce::Label filter_readout_;
};

} // namespace pun::app
