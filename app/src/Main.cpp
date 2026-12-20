// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// pun.ktu.red/3 desktop app: the engine, the audio device adapter, the input
// sources (computer keyboard, MIDI) and the screen frame (issue #76, ADR
// 0048): a GPU-drawn main window whose blocks the phase 5 issues fill in,
// over a view model that is the engine event queue's single consumer. The
// old device setup and engine test window (issues #5 onwards) opens with
// --utility, beside the frame. The window shows first; the audio device
// opens after it, one driver per message-loop turn (issue #8), and the log
// records the startup timings (window shown / painted, each open attempt,
// device opened) in ms after process start.
//
// Command line:
//   <file.punk3>         open that set at start (or an older .punset; issue #341, ADR 0371): the first
//                        argument that isn't a flag, relative to the working directory; one that can't be
//                        read says CAN'T OPEN on the red line and the app starts as without it
//
// On a Mac the Finder passes a double-clicked set to the app itself, not on the command line (issue #344):
// anotherInstanceStarted, also for the set the app was started with. It reaches an independent run too.
//
// One running app (issue #341, #345, ADR 0371; Windows, macOS, Linux): a start while the app runs hands its
// set file to it (the unsaved box asks first) and quits; without a file the running app comes to
// the front. Test and automation runs are independent: they neither hand over nor receive, so they
// never touch the player's running app. A run is independent when it has --settings (its own
// settings folder) or ends, captures or measures itself: --quit-after, --snapshot, --snapshot-gl,
// --gallery-snapshot, --capture-frames, --measure-frames (ui::parse_launch, pun/ui/launch.hpp).
//   --instance-id=<id>   tests: take part in the one-app rule even when independent, in the group
//                        "pun.ktu.red.3-<id>" (two test runs check the hand-over without the player's app)
//
// For diagnostics and automated smoke runs:
//   --utility           also open the utility window (device setup, diagnostics, engine tests)
//   --gallery            also open the control gallery (every control primitive in every state)
//   --gallery-snapshot=<file>  open the gallery; 1.5 s after start render it into a PNG and log its paint time
//   --size=<w>x<h>       the frame's size, exact (default: 1920x1080 fitted inside the monitor's work area
//                        with the title bar, or the window as it was left: window.xml next to the settings;
//                        a --snapshot or --measure-frames run without --size is 1920x1080 exact)
//   --fullscreen         start in the borderless full-screen window (Alt+Enter toggles it); with --size,
//                        --snapshot, --measure-frames or --fullscreen the window state is neither restored
//                        nor saved
//   --view=scenes        start on SCENES (default INSTRUMENT; TAB switches)
//   --bottom=<px>        the bottom row's height: 64, 220 (default) or 400
//   --no-visuals         the visuals off (the column fills the width)
//   --no-opengl          draw with the software renderer (for comparison)
//   --no-text-cache      draw every string directly, not from the text image cache (for comparison)
//   --no-layer-cache     paint every part directly, not from its last paint (for comparison; issue #204)
//   --fullscreen-visuals start in full-screen visuals (the top bar's strip; F11 / Esc leave)
//   --learn              start in MIDI learn (Ctrl+L)
//   --mappings           debug: start with MAPPINGS... open (the set menu's panel, issue #181)
//   --demo-learn=waiting[:<action>]  debug: MIDI learn on, a part picked and waiting for a control: CLICK,
//                        or the app action named (e.g. track_mute_1); on --demo-mappings's mapping (issue #389)
//   --demo-mappings      debug: MAPPINGS... open on a made-up mapping with 10 learned bindings (pads on
//                        CH10, knobs on CH1); this session only, nothing saved to the mapping file (issue #389)
//   --demo-licence       debug: start with ABOUT... open on its AGPLv3 tab (issue #210, #401)
//   --demo-about[=<tab>] debug: start with ABOUT... open on about (default), voices (made-up
//                        voices, nothing read), notices, content or agpl (issue #401)
//   --demo-menu=<m>      debug: a menu open inside the frame, for the manual's pictures: logo (the logo menu)
//                        or help (the ? held's MANUAL ... OPEN LOG FOLDER), issue #382
//   --demo-set-name=<n>  debug: the set shown as named <n> and changed (unsaved), in the logo's small line
//                        and the logo menu's head; nothing is saved or written (issue #386)
//   --sounds             debug: start with SOUNDS... open on the selected track (the factory sounds, issue #182)
//   --sounds-mine        debug: start with SOUNDS... open on its MINE tab (your own sounds, issue #195)
//   --sounds-instruments debug: start with SOUNDS... open on its INSTRUMENTS tab (issue #245)
//   --import=<file>      debug: start with SOUNDS... open, importing that .sfz or .dspreset (issue #199)
//   --save-sound         debug: start with SAVE SOUND's box open on the selected track (issue #194)
//   --get-voices         debug: start with GET VOICES... open, its list read (issue #394)
//   --demo-tracks        debug: the TRACKS row with 14 tracks in every state it shows (not engine state);
//                        02 selected, holding a sound; combines with --demo-shape and --demo-midi-fx (issue #385)
//   --demo-solo          debug: with --demo-tracks, tracks 01 and 04 soloed (issue #177)
//   --tracks-scroll=<n>  1 s after start, scroll the TRACKS row to its n-th cell (0-based)
//   --tracks-duplicate   1 s after start, DUPLICATE the selected track (issue #233)
//   --tracks-edit        1 s after start, open the TRACKS row's edit strip on the selected track
//   --demo-sound-in=<p>  debug: the selected track as an empty track in a SOUND IN phase (listening, armed,
//                        nothing, lost, loading, analyzing, loaded, failed, drop, nosource) and
//                        RECENT SOUNDS rows (not engine state)
//   --demo-keymap        debug: the keymap editor open on --demo-shape=keymap's 120 zones, a chord of
//                        zones sounding (issue #201); =drag: the selected zone's Key Hi edge dragged
//                        to and fro (issue #202)
//   --demo-shape=<s>     debug: a generated sound published to the selected track in a SHAPE state (a, ab,
//                        loop, pingpong, reverse, playheads, drag, tape, struck, take, cut, cutdrag, fenv;
//                        filterkey: tape with Cutoff in KEY at +12 ST, issue #440; osc,
//                        oscab: oscillators, issue #169; pitchenv: fenv with PITCH +24 ST, P.DECAY
//                        80 ms, the PITCH view, issue #334, #358; fm: FM on, the FM
//                        envelope chosen, issue #171; tempo: the loop on and
//                        the TEMPO strip open, issue #174; slices: A in SLICES,
//                        EQUAL 32, two slices playing, issue #185; stretch: BARS
//                        with KEEP PITCH, always STRETCHING, issue #189; warp: 32
//                        warp markers, the WARP view on, issue #191; keymap: a
//                        120-zone keymap, issue #199; channels: a silent left
//                        side, CHANNELS R, issue #295; speech, speechab,
//                        robot: SPEECH, its words made, speechja: with the
//                        hint for kana, speechlist: its languages open, world: in
//                        MODE WORLD, speechvoices: its VOICE list open (issue #431),
//                        speechmaking: its words never done, oscstrip: OSC
//                        A's strip (OSC, SPEECH) over a sample, issue #353;
//                        removeb: ab with REMOVE B armed, issue #436;
//                        nob: a with the Sound toggle on B (no B), issue #447;
//                        "-vari" after a state
//                        sets VARI to x1.50, issue #297; "-zoom", "-whole",
//                        "-zooming" set the wave's view, then "-p<n>" shows the
//                        controls' page n, e.g. ab-zoom-p2), playheads in the view state
//   --demo-midi-fx=<s>   debug: a MIDI FX chain on the selected track (engine state) in a state of the row
//                        (empty, n1-n4, arp, arpmod, arpmodoff, chord, armed, offset, off, bypass, latch, edit, add, replace,
//                        print, printarmed, print4)
//   --demo-clip-bar=<s>  debug: a sound and a clip on the selected track in a CLIP BAR state (steps, empty,
//                        playing, armed, rec, linked, copy, recent, undo, heard; issue #85; quarter,
//                        half, bar: steps at 1/4, 1/2, 1 BAR, issue #132; veldrag, veldrag-lane:
//                        a velocity drag held, its VEL tag, issue #331; text: a SPEECH sound and the
//                        clip's TEXT, playing, textdefault, textmany, textfew, textphrase, textja,
//                        textedit, textjaedit, issue #354; clearrow: a row's label held,
//                        CLEAR ROW?, issue #370; addlastlen: no clip, + ADD LAST held: its
//                        length picker open, issue #372)
//   --demo-track-fx=<s>  debug: effects and channel settings on the selected track (engine state), TRACK FX
//                        (F2) latched, meters in the view state (empty, n4, tremolo, distortion, bitcrusher, lofi, autopan, ratemod, delayreverb, eq,
//                        filter, comp, mix, mute, cue, clip, bypass, off, edit, add, replace; issue #86;
//                        n6, n6p2, n6add, n6edit, issue #219; spec, specpre: VIEW = SPECTRUM with the
//                        readout at 1.2 kHz and --demo-spectrum's mix, issue #225; gatefx, gateopen, gatekey:
//                        a gated reverb and two more GATEs, the KEY list open, issue #336; chopfx, chopsteps,
//                        chopmod: CHOPs, the big steps of one drawn by hand and of one modulated, issue #338)
//   --demo-panel-knobs=<id> debug: that panel focused for the knobs, its K tags held ("trackfx_fx2",
//                        "midifx_fx1"; issue #236; "shape_env", "shape_fm", "shape_wave_a"... issue
//                        #237), once it exists
//   --demo-spectrum      debug: the spectrum's taps read a made-up mix (a kick, a bass, a pad, hats,
//                        a snare) instead of the engine's: no device or sound needed (issue #225)
//   --demo-master=<s>    debug: MASTER (F4) latched in a state (default, reducing, clip, cue, nocue,
//                        click, off, pick; issue #87; device, lost, pickdevice: CUE on a second device,
//                        issue #104; spectrum: VIEW: SPECTRUM with tracks 1-4 holding oscillator notes,
//                        the master fader down, issue #226): engine settings, meters and GR in the view state
//   --demo-modulators=<s> debug: a modulator bank in the engine, MODULATORS (F3) latched, the outputs drawn
//                        from the settings (bank, empty, page2, full, off; issue #120; the editor on a
//                        selected type: lfo, random, macro, env, note, step; issues #121-#123; macro-op:
//                        M11 = M2 x INV M3, issue #441; the target
//                        list: targets, targets-step, targets-end; issue #124; SCENE: scene,
//                        scene-page2, scene-none; issue #259)
//   --demo-scenes=<s>    debug: scenes and clips in the engine, SCENES shown, the tracks' clips and launches
//                        in the polled view (empty, grid, playing, pending, follow, cell, scrolled, put,
//                        strip, cellstrip; issue #88; pick, pickedge: a cell's clip list, issue #328;
//                        cellstripempty: an empty cell's strip, issue #329;
//                        hear, hearmain: HEAR on a row of it, on CUE / MAIN, issue #330;
//                        tempo, tempodown, temposcene, tempostrip, tempostripoff: scenes with a TEMPO, a
//                        RAMP moving it, the strip's TEMPO and RAMP, issue #340)
//   --demo-chain=<s>     debug: a 40-step SONG CHAIN over the scenes demo, its position from the clock (playing,
//                        held, cued, stopped, empty, loop, scrolled; issue #146; edit: step 6 selected, with
//                        --bottom=400, issue #147)
//   --demo-export=<s>    debug: the EXPORT panel open over the chain (open), or with an export running
//                        throughout (render: started again when one ends); implies --demo-chain=playing
//                        (issue #160)
//   --demo-from-set=<s>  debug: FROM SET open on a made-up set written to a temp file: pick (the recent
//                        sets), browse, hear (a clip playing, the preview stood in for), confirm (TRACK OVER
//                        asking), copied (a clip copied) (issue #450)
//   --demo-hum=<s>       debug: HUM TO CLIP's preview open on a made-up melody (notes; minor: A MINOR, OCT +1,
//                        STRENGTH 60%; none: breath only, no notes found; finding: always looking; issue #356;
//                        track: HUM pressed on the selected track's own sound, issue #360;
//                        sing: HUM open on SING, with the input there is; ready, waiting, recording: SING
//                        as it looks then, issue #357)
//   --export-folder=<p>  debug, tests: exports go to this folder instead of the set's exports folder
//   --demo-visuals=<s>   debug: music in the view state, KEYS held and the VISUALS in a state (playing, idle,
//                        sixteen (16 tracks), in, out, calm, crt, block, mono, palette, strip, picker, nogif, slowed, frozen,
//                        toobig, off; issue #89); the choice is not saved
//   --snapshot=<file>    1.5 s after start, render the frame into a PNG (the visuals through their CPU
//                        path; with OpenGL also <file>-gl.png, the GL visuals read back)
//   --snapshot-delay=<ms> with --snapshot: that long after start instead (at least 1.5 s; issue #226)
//   --snapshot-gl=<file> 1.5 s after start, render the frame's components through the OpenGL renderer
//                        into a PNG, read back (not the GL visuals under them), with the parts drawn from
//                        their layers, and <file>-direct.png with every part painted directly; logs how
//                        many pixels differ (issue #204)
//   --capture-frames=<dir> --capture-count=<n> [--capture-fps=<f>]
//                        1.5 s after start, write n frames of the visuals (the GL picture read back, as
//                        --snapshot's <file>-gl.png: the visuals alone, no strip or words over them) to
//                        <dir>/frame-00001.png ... at f frames per second (default 30), then quit (issue #205,
//                        the website's video). The UI clock steps exactly 1/f per frame (the visuals, the
//                        demo's music), so n frames are n/f s of animation however long each takes to write.
//                        Removes the frame-*.png already in <dir>; a test run (no window state, no autosave).
//                        E.g. --size=1920x1080 --fullscreen-visuals --demo-visuals=crt --driver=none
//   --measure-frames=<s> 2 s after start, time the frame loop for s seconds repainting what
//                        changed, then s seconds repainting everything; logged
//   --measure-components[=<d>] with --measure-frames, also each component's paint time down to depth d
//                        (default 3; 0: the blocks only; mean / max; issue #204)
//   --settings=<file>    device settings file (default %APPDATA%/pun.ktu.red.3/audio-device.xml);
//                        the log goes next to it (pun.ktu.red.3.log)
//   --driver=<type>      offer only this driver type, e.g. "Windows Audio", and ignore saved settings
//   --mapping=<file>     input mapping (default input-mapping.json next to the settings; the
//                        built-in default mapping when that file does not exist)
//   --write-default-mapping=<file>  write the built-in mapping as JSON (a starting point to edit)
//   --dump-controls=<file>  write every control (screen name, panel, range, default, choices) as JSON
//                        and quit at once: no log, no device, no window (issue #377, ADR 0407; the
//                        site's manual check reads it)
//   --play-test-note     press key H (A4 in the default mapping) through the keyboard source
//                        from 0.5 s to 1.5 s after start
//   --quit-after=<s>     quit after s seconds, logging a summary (unsaved changes or not)
//   --sets-folder=<dir>  where OPEN... and SAVE AS... start (default Documents/pun.ktu.red.3/sets)
//   --sounds-folder=<dir> where SAVE SOUND writes and MINE lists (default Documents/pun.ktu.red.3/sounds; #194, #195)
//   --packs-folder=<dir> where packs install and INSTRUMENTS lists them (default Documents/pun.ktu.red.3/packs; #245)
//   --voices-folder=<dir> where the NEURAL voices and VOICES packs are (default Documents/pun.ktu.red.3/voices;
//                        a test run's, issue #403)
//   --voices-index=<url or file>  where GET VOICES... reads the VOICES packs' index (default
//                        https://dl.ktu.red/voices/index.json; a path is relative to the working folder; #394)
//   --demo-unsaved[=new|quit][:<n>]  debug: a change, then NEW (or quitting): the unsaved box
//                        shows, its highlight moved n buttons to the right (issue #235)
//   --autosave-seconds=<s>  autosave every s seconds while unsaved (default 120; issue #142). Autosave
//                        and recovery (<settings folder>/recovery) are off with --quit-after
//   --demo-device        debug: the frame as if a device ("Audio Interface", 48 kHz, 128 frames) were
//                        open: no NO AUDIO DEVICE message, a made-up CPU load, 2 inputs; no device
//                        opens for it (issue #384; the manual's pictures run with --driver=none)
//   --demo-help-tap      debug: after 1 s the bar's message as after a tap on ?, MANUAL: <topic> for
//                        what is on screen (e.g. TRACK FX with --demo-track-fx); no browser (issue #387)
//   --demo-settings     debug: SETTINGS drawn inside the frame (so --snapshot shows it) on made-up
//                        drivers, devices, MIDI inputs and CUE OUT; nothing real is listed or opened
//                        (issue #388). The set menu's SETTINGS still opens the real window
//   --demo-recover       debug: the recovery offer (RECOVER LATE SET (23:41)) in the top bar; nothing
//                        is read, written or deleted (issue #388)
//   --demo-rt-warning    debug: NO REAL-TIME PRIORITY: SEE UTILITY WINDOW in the top bar, as Linux says
//                        it, on any platform (issue #388)
//   --demo-change        debug: a change (tempo 128) after 0.8 s, no box: the dot shows (autosave)
//   --meter=3|4          debug: the set's meter at start, 3/4 or 4/4 (ADR 0323)
//   --take-library=<dir> where kept takes are written and RECENT SOUNDS lists them
//                        (default %APPDATA%/pun.ktu.red.3/recent-sounds)
//   --clip-library=<dir> where KEEP writes clips and RECENT CLIPS lists them
//                        (default %APPDATA%/pun.ktu.red.3/recent-clips)

#include "DeviceSetupComponent.h"
#include "ui/ControlGallery.h"
#include "ui/CueOutputs.h"
#include "ui/FrameComponent.h"
#include "ui/SettingsWindow.h"
#include "ui/SpeechKit.h"
#include "ui/LayerCache.h"
#include "ui/TextCache.h"
#include "ui/Theme.h"
#include "ui/WindowPlacement.h"

#include <pun/engine/engine.hpp>
#include <pun/platform/app_folders.hpp>
#include <pun/platform/audio_device_adapter.hpp>
#include <pun/platform/clip_library.hpp>
#include <pun/platform/computer_keyboard_source.hpp>
#include <pun/platform/home_path.hpp>
#include <pun/platform/input_manager.hpp>
#include <pun/platform/input_permission.hpp>
#include <pun/platform/mapping_file.hpp>
#include <pun/platform/midi_input_source.hpp>
#include <pun/platform/platform.hpp>
#include <pun/platform/process_clock.hpp>
#include <pun/platform/recovery_file.hpp>
#include <pun/platform/settings_file.hpp>
#include <pun/platform/recent_sounds.hpp>
#include <pun/platform/take_library.hpp>
#include <pun/platform/test_tone.hpp>
#include <pun/ui/control_dump.hpp>
#include <pun/ui/demo_device.hpp>
#include <pun/ui/demo_learn.hpp>
#include <pun/ui/launch.hpp>
#include <pun/ui/view_model.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#if JUCE_LINUX
#include <pun/platform/instance_socket.hpp>
#elif JUCE_WINDOWS
#include <pun/platform/instance_pipe.hpp>
#endif

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pun::app {
namespace {

void log(const juce::String& line)
{
    juce::Logger::writeToLog(juce::Time::getCurrentTime().toString(false, true, true, true) + "  " + line);
}

// Issue #274: Android numbers a MIDI device anew each time it is plugged in,
// so its inputs open when they appear (MidiInputSource).
#if JUCE_ANDROID
constexpr bool on_android = true;
#else
constexpr bool on_android = false;
#endif
constexpr bool open_every_midi_input = on_android;

juce::String since_start()
{
    // Issue #274: the platform's clock (/proc on Linux and Android).
    return juce::String(platform::ms_since_process_start(), 0) + " ms after process start";
}

juce::String describe(const platform::DeviceStatus& s)
{
    if (!s.open && s.opening) {
        return "opening a device" + (s.trying.isNotEmpty() ? " (trying " + s.trying + ")" : juce::String());
    }
    if (!s.open) {
        return "no device open (" + s.type_name + ")" + (s.problem.isNotEmpty() ? ": " + s.problem : juce::String());
    }
    juce::String text;
    text << "device open: type=\"" << s.type_name << "\" output=\"" << s.output_device << "\" input=\""
         << s.input_device << "\" rate=" << juce::String(s.sample_rate, 0) << " buffer=" << s.buffer_size << " ("
         << juce::String(s.to_ms(s.buffer_size), 2) << " ms) input_latency=" << s.input_latency << " ("
         << juce::String(s.to_ms(s.input_latency), 2) << " ms) output_latency=" << s.output_latency << " ("
         << juce::String(s.to_ms(s.output_latency), 2) << " ms) channels=" << s.input_channels << " in/"
         << s.output_channels << " out";
    if (s.problem.isNotEmpty()) {
        text << " problem=\"" << s.problem << "\"";
    }
    return text;
}

#if JUCE_WINDOWS
// The exe's icon for every window (ADR 0355). JUCE loads one 32 px image for
// all uses; this takes the sizes drawn for the title bar and for Alt+Tab at
// the window's scaling. JUCE's windows share one window class, so once is
// enough.
void set_window_icons(const juce::Component& window)
{
    const auto hwnd = static_cast<HWND>(window.getWindowHandle());
    const UINT dpi = GetDpiForWindow(hwnd);
    for (const auto& [slot, metric] : {std::pair{GCLP_HICON, SM_CXICON}, std::pair{GCLP_HICONSM, SM_CXSMICON}}) {
        const int size = GetSystemMetricsForDpi(metric, dpi);
        // Not LR_SHARED: it would give both slots the same size. Kept until the app ends.
        if (HANDLE icon = LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, 0)) {
            SetClassLongPtrW(hwnd, slot, reinterpret_cast<LONG_PTR>(icon));
        }
    }
}
#endif

// The main window: the screen frame (issue #76), drawn through OpenGL.
// Issue #99 (ADR 0121): it opens fitted inside its monitor's work area, title
// bar included, or where it was left (maximised, full-screen); Alt+Enter
// toggles a borderless full-screen window on its monitor. --size is exact.
class FrameWindow final : public juce::DocumentWindow {
public:
    struct Placement {
        bool exact = false;                          // --size (or a snapshot / measurement): as given, centred
        std::optional<ui::window::State> saved;      // window.xml
        bool fullscreen = false;                     // --fullscreen
    };

    // GCC 11 (the AppImage's Ubuntu 22.04) and 13 at -O3 read the saved
    // window state's optional as maybe uninitialised where it is only read
    // when set: a false positive (-Wmaybe-uninitialized), off for this
    // constructor alone.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
    FrameWindow(const juce::String& name, ui::ViewModel& model, FrameComponent::Options options, int width,
                int height, const Placement& placement)
        : juce::DocumentWindow(name, theme::background, juce::DocumentWindow::allButtons), fullscreen_(*this)
    {
        setUsingNativeTitleBar(true);
        content_ = new FrameComponent(model, options);
        content_->setSize(width, height);
        setContentOwned(content_, true);
        setResizable(true, false);
        const std::optional<ui::window::State> saved = placement.exact ? std::nullopt : placement.saved;
        if (placement.exact) {
            centreWithSize(getWidth(), getHeight());
        } else {
            window_placement::place_restored(*this, saved ? std::optional(saved->bounds) : std::nullopt, width,
                                             height);
        }
#if JUCE_WINDOWS
        set_window_icons(*this);
#endif
        setVisible(true);
#if JUCE_ANDROID
        // Issue #279: always immersive (JUCE's kiosk mode on Android hides
        // the status bar and the navigation bar or taskbar; a swipe from
        // the edge shows them for a moment).
        fullscreen_.set(true);
#else
        // The flags read once, as plain bools (GCC's dist build read the
        // optional's flags as maybe uninitialised: -Wmaybe-uninitialized).
        const ui::window::State saved_or_none = saved.value_or(ui::window::State{});
        const bool saved_fullscreen = saved_or_none.fullscreen;
        const bool saved_maximised = saved_or_none.maximised;
        if (placement.fullscreen || saved_fullscreen) {
            fullscreen_.set(true, saved_maximised);
        } else if (saved_maximised) {
            setFullScreen(true); // JUCE's name for maximised
        }
#endif
        content_->on_toggle_fullscreen_window = [this] { toggle_fullscreen(); };
        content_->grabKeyboardFocus();
    }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

    void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }

    // Alt+Enter when the frame did not see it (nothing focused in it).
    bool keyPressed(const juce::KeyPress& key) override
    {
        if (window_placement::is_fullscreen_key(key)) {
            toggle_fullscreen();
            return true;
        }
        return juce::DocumentWindow::keyPressed(key);
    }

    void toggle_fullscreen()
    {
        if constexpr (on_android) {
            return; // issue #279: the frame stays immersive
        }
        fullscreen_.toggle();
        log(juce::String("full-screen window ") + (fullscreen_.on() ? "on" : "off") + " (" + juce::String(getWidth())
            + "x" + juce::String(getHeight()) + ")");
        if (!hasKeyboardFocus(true)) {
            content_->grabKeyboardFocus();
        }
        if (on_state_changed) {
            on_state_changed();
        }
    }

    [[nodiscard]] bool fullscreen() const noexcept { return fullscreen_.on(); }
    [[nodiscard]] ui::window::State window_state() { return fullscreen_.state(); }
    std::function<void()> on_state_changed; // full-screen toggled

    [[nodiscard]] FrameComponent& content() noexcept { return *content_; }

private:
    FrameComponent* content_ = nullptr; // owned by the window
    window_placement::FullScreen fullscreen_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FrameWindow)
};

// The utility window (issues #5, #6 onwards): device setup, diagnostics and
// engine test controls, opened with --utility. Not product UI.
class UtilityWindow final : public juce::DocumentWindow {
public:
    UtilityWindow(const juce::String& name, engine::Engine& engine, ui::ViewModel& model,
                  platform::AudioDeviceAdapter& adapter,
                  platform::InputManager& inputs, platform::TakeLibrary* library, platform::RecentSounds* recent,
                  platform::ClipLibrary* clips, bool quit_on_close, const juce::Component* beside)
        : juce::DocumentWindow(name + " UTILITY",
                               juce::Desktop::getInstance().getDefaultLookAndFeel().findColour(
                                   juce::ResizableWindow::backgroundColourId),
                               juce::DocumentWindow::allButtons),
          quit_on_close_(quit_on_close)
    {
        setUsingNativeTitleBar(true);
        content_ = new DeviceSetupComponent(engine, model, adapter, inputs, library, recent, clips);
        setContentOwned(content_, false);
        setResizable(true, true);
        window_placement::place_fitted(*this, 1180, 1498, beside); // fitted to the work area (issue #99)
        setVisible(true);
        content_->grabKeyboardFocus();
    }

    // Opened with --utility, closing it quits, as before (it is the engine test
    // bench); opened from the set menu (issue #79), it only hides.
    void closeButtonPressed() override
    {
        if (quit_on_close_) {
            juce::JUCEApplication::getInstance()->systemRequestedQuit();
        } else {
            setVisible(false);
        }
    }

    [[nodiscard]] DeviceSetupComponent& content() noexcept { return *content_; }

private:
    DeviceSetupComponent* content_ = nullptr; // owned by the window
    bool quit_on_close_ = true;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(UtilityWindow)
};

// The control gallery (issue #77): every primitive in every state, opened
// with --gallery. Closing it closes only it.
class GalleryWindow final : public juce::DocumentWindow {
public:
    // Fitted to the work area (issue #99), or exactly its size for --gallery-snapshot.
    GalleryWindow(const juce::String& name, const juce::Component* beside, bool exact)
        : juce::DocumentWindow(name + " CONTROL GALLERY", theme::background, juce::DocumentWindow::allButtons)
    {
        setUsingNativeTitleBar(true);
        content_ = new ControlGallery();
        setContentOwned(content_, true);
        setResizable(true, false);
        if (exact) {
            centreWithSize(getWidth(), getHeight());
        } else {
            window_placement::place_fitted(*this, getWidth(), getHeight(), beside);
        }
        setVisible(true);
        content_->grabKeyboardFocus();
    }

    void closeButtonPressed() override { setVisible(false); }

    [[nodiscard]] ControlGallery& content() noexcept { return *content_; }

private:
    ControlGallery* content_ = nullptr; // owned by the window

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GalleryWindow)
};

// One running app (issue #341, ADR 0371). JUCE's own handling
// (moreThanOneInstanceAllowed) can't let test runs be independent or make a
// relative path absolute before it is handed over, so the app does it:
// the first start in a group (ui::Launch::group) holds a lock named after
// it and listens; a later start in the group hands its set file over, waits
// for the answer and quits: platform::InstancePipe's on Windows (issue #365)
// and platform::InstanceSocket's on Linux (issue #345). On macOS it is JUCE's
// lock and broadcast message ("<group>/<hand-over line>"), which has no
// answer. Android runs one app anyway.
enum class InstanceStart {
    first,       // the running app of its group, or on its own
    handed_over, // the running app has it: quit
    no_answer,   // Windows, Linux: one runs but doesn't answer: say so and quit
};

#if JUCE_LINUX || JUCE_WINDOWS
constexpr bool one_instance_supported = true;

#if JUCE_LINUX
using Meeting = platform::InstanceSocket;
#else
using Meeting = platform::InstancePipe;
#endif

class InstanceLink final {
public:
    explicit InstanceLink(const std::string& group) : meeting_(group) {}

    [[nodiscard]] InstanceStart start(const ui::Launch& launch)
    {
        const std::u8string set_file = launch.set_file.u8string(); // on Linux the name's bytes as they are
        switch (meeting_.start(std::string(set_file.begin(), set_file.end()))) {
        case Meeting::Result::first:
            return InstanceStart::first;
        case Meeting::Result::handed_over:
            return InstanceStart::handed_over;
        case Meeting::Result::no_answer:
            return InstanceStart::no_answer;
        case Meeting::Result::unavailable:
            break;
        }
        alone_ = true;
        return InstanceStart::first;
    }
    [[nodiscard]] bool alone() const noexcept { return alone_; }

    // Later starts arrive on the meeting's thread and go to the message
    // thread, which answers them; one that stopped waiting is dropped, and so
    // is one that comes while the app quits (its start then runs by itself).
    void listen(std::function<void(const ui::Launch&)> on_start)
    {
        on_start_ = std::make_shared<std::function<void(const ui::Launch&)>>(std::move(on_start));
        meeting_.listen([weak = std::weak_ptr(on_start_)](std::shared_ptr<platform::HandedOver> handed) {
            juce::MessageManager::callAsync([weak, handed = std::move(handed)] {
                const auto on = weak.lock();
                if (on == nullptr) {
                    return;
                }
                if (!handed->take()) {
                    log("another start: gave up waiting; not opened");
                    return;
                }
                // The path is an argument of its own, so it's checked as the command line's.
                (*on)(ui::parse_launch(std::vector<std::string>{handed->path()}, {}));
            });
        });
    }

private:
    std::shared_ptr<std::function<void(const ui::Launch&)>> on_start_;
    Meeting meeting_; // its thread ends before on_start_ goes
    bool alone_ = false;
};
#else
#if JUCE_MAC
constexpr bool one_instance_supported = true;
#else
constexpr bool one_instance_supported = false;
#endif

std::filesystem::path working_directory();

class InstanceLink final : public juce::ActionListener {
public:
    explicit InstanceLink(const std::string& group)
        : lock_(juce::String(juce::CharPointer_UTF8(group.c_str())) + "-instance"),
          prefix_(juce::String(juce::CharPointer_UTF8(group.c_str())) + "/")
    {
    }
    ~InstanceLink() override
    {
        if (listening_) {
            juce::MessageManager::getInstance()->deregisterBroadcastListener(this);
        }
    }
    InstanceLink(const InstanceLink&) = delete;
    InstanceLink& operator=(const InstanceLink&) = delete;

    // The first start in the group: the lock is ours (until the app ends).
    // A later start: the line goes to the running app.
    [[nodiscard]] InstanceStart start(const ui::Launch& launch)
    {
        if (lock_.enter(0)) {
            return InstanceStart::first;
        }
        const std::string line = ui::hand_over_line(launch);
        juce::MessageManager::broadcastMessage(prefix_ + juce::String(juce::CharPointer_UTF8(line.c_str())));
        return InstanceStart::handed_over;
    }
    [[nodiscard]] bool alone() const noexcept { return false; }

    // The first start: lines handed over arrive here, on the message thread.
    void listen(std::function<void(const ui::Launch&)> on_start)
    {
        on_start_ = std::move(on_start);
        juce::MessageManager::getInstance()->registerBroadcastListener(this);
        listening_ = true;
    }

    void actionListenerCallback(const juce::String& message) override
    {
        if (on_start_ && message.startsWith(prefix_)) {
            on_start_(ui::parse_launch(message.substring(prefix_.length()).toStdString(), working_directory()));
        }
    }

private:
    juce::InterProcessLock lock_;
    juce::String prefix_;
    std::function<void(const ui::Launch&)> on_start_;
    bool listening_ = false;
};
#endif

std::filesystem::path working_directory()
{
    return std::filesystem::path(juce::File::getCurrentWorkingDirectory().getFullPathName().toWideCharPointer());
}

// The name the user sees (ADR 0239): the window titles and the log's first
// line. getApplicationName() stays pun.ktu.red.3 (PRODUCT_NAME): it names the
// exe and the log file, as the folders and file formats keep that name.
const juce::String visible_name{"pun.ktu.red/3"};

class Application final : public juce::JUCEApplication {
public:
    const juce::String getApplicationName() override { return JUCE_APPLICATION_NAME_STRING; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    // One running app is the app's own rule (InstanceLink), not JUCE's.
    bool moreThanOneInstanceAllowed() override { return true; }

    void initialise(const juce::String& command_line) override
    {
        const juce::ArgumentList args(getApplicationName(), command_line);

        // Issue #377 (ADR 0407): the controls as JSON, then quit, before
        // anything else: no log, no device, no window, no hand-over.
        if (const juce::String dump = args.getValueForOption("--dump-controls"); dump.isNotEmpty()) {
            const auto file = juce::File::getCurrentWorkingDirectory().getChildFile(dump);
            const std::string json = ui::controls_json(ui::dump_controls(), visible_name.toStdString(),
                                                       getApplicationVersion().toStdString());
            if (!file.replaceWithData(json.data(), json.size())) {
                std::cerr << "could not write the controls to " << file.getFullPathName().toStdString() << "\n";
                setApplicationReturnValue(1);
            }
            quit();
            return;
        }

        // Issue #341 (ADR 0371): the set named on the command line, and one
        // running app: a later start hands its set over and quits. The
        // arguments as the OS split them (quotes and spaces resolved).
        std::vector<std::string> launch_args;
        for (const auto& a : getCommandLineParameterArray()) {
            launch_args.push_back(a.toStdString());
        }
        const ui::Launch launch = ui::parse_launch(launch_args, working_directory());
        // It opens with the window's first frame (open_waiting_set), unless
        // another arrives before that.
        if (!launch.set_file.empty()) {
            (void)outside_sets_.arrive({launch.set_file, launch.ignored});
        }
        if (one_instance_supported && launch.single_instance()) {
            instance_ = std::make_unique<InstanceLink>(launch.group());
            const InstanceStart start = instance_->start(launch);
            if (start != InstanceStart::first) {
                instance_.reset();
                if (start == InstanceStart::no_answer) {
                    say_no_answer_and_quit(launch);
                } else {
                    quit(); // nothing else started: no log, no device, no window
                }
                return;
            }
            instance_->listen([this](const ui::Launch& other) { another_start(other); });
        }

        // Long options take their value as --name=value (juce::ArgumentList).
        const juce::String settings_arg = args.getValueForOption("--settings");
        settings_ = std::make_unique<platform::SettingsFile>(
            settings_arg.isNotEmpty() ? juce::File::getCurrentWorkingDirectory().getChildFile(settings_arg)
                                      : platform::SettingsFile::default_location());
        (void)settings_->file().getParentDirectory().createDirectory();
        // Issue #381 (ADR 0408): the home folder is written as ~, so a pasted
        // log doesn't carry the user's name.
        logger_ = std::make_unique<platform::HomeTildeFileLogger>(
            settings_->file().getSiblingFile(getApplicationName() + ".log"),
            visible_name + " " + getApplicationVersion() + " (" + platform::describe() + ")", 256 * 1024,
            platform::this_home_folder(), platform::this_path_style());
        juce::Logger::setCurrentLogger(logger_.get());
        log("initialise at " + since_start());

        // The test sound: built here, off the audio thread, and published
        // before the device starts. Nothing plays until a snapshot with a
        // sample is published.
        engine_ = std::make_unique<engine::Engine>();
        engine_->publish(platform::make_test_tone_snapshot());

        // Kept takes are written to the library folder (issue #15), on the
        // library's own thread.
        const juce::String library_arg = args.getValueForOption("--take-library");
        platform::TakeLibrarySettings library_settings;
        library_settings.folder =
            library_arg.isNotEmpty()
                ? std::filesystem::path(
                      juce::File::getCurrentWorkingDirectory().getChildFile(library_arg).getFullPathName().toWideCharPointer())
                : platform::TakeLibrary::default_location();
        library_ = std::make_unique<platform::TakeLibrary>(std::move(library_settings));
        engine_->set_take_sink(library_.get());
        log("kept takes go to " + juce::String(library_->folder().wstring().c_str()));

        // RECENT SOUNDS (issue #20): the index over the library, opened on its
        // own thread; the library tells it about every write.
        platform::RecentSoundsSettings recent_settings;
        recent_settings.folder = library_->folder();
        recent_ = std::make_unique<platform::RecentSounds>(std::move(recent_settings));
        library_->set_listener([recent = recent_.get()](const platform::TakeWrite& w) { recent->take_written(w); });

        // KEEP and RECENT CLIPS (issue #38): the clip library, on its own thread.
        const juce::String clips_arg = args.getValueForOption("--clip-library");
        platform::ClipLibrarySettings clip_settings;
        clip_settings.folder =
            clips_arg.isNotEmpty()
                ? std::filesystem::path(
                      juce::File::getCurrentWorkingDirectory().getChildFile(clips_arg).getFullPathName().toWideCharPointer())
                : platform::ClipLibrary::default_location();
        clips_ = std::make_unique<platform::ClipLibrary>(std::move(clip_settings));
        log("kept clips go to " + juce::String(clips_->folder().wstring().c_str()));

        platform::AudioDeviceAdapter::Options options;
        const juce::String only_driver = args.getValueForOption("--driver");
        if (only_driver.isNotEmpty()) {
            options.device_types = [only_driver](juce::OwnedArray<juce::AudioIODeviceType>& types) {
                platform::create_default_device_types(types);
                for (int i = types.size(); --i >= 0;) {
                    if (types[i]->getTypeName() != only_driver) {
                        types.remove(i);
                    }
                }
            };
        }
        // Issue #274: on Android the inputs open once RECORD_AUDIO is granted,
        // asked the first time SOUND IN needs the input (watch_input_permission).
        input_permission_ = std::make_unique<platform::InputPermission>(platform::InputPermission::juce_system());
        options.inputs_allowed = input_permission_->granted();
        if (!options.inputs_allowed) {
            log("input permission: not granted yet; the device opens without inputs");
        }
        adapter_ = std::make_unique<platform::AudioDeviceAdapter>(*engine_, options);
        input_permission_->on_answer = [this](bool granted) {
            log(granted ? "input permission: granted; opening the inputs" : "input permission: refused; no inputs");
            if (granted) {
                adapter_->set_inputs_allowed(true);
            }
            if (view_model_ != nullptr) {
                view_model_->report_input_refused(!granted);
            }
        };
        adapter_->on_change = [this] { device_changed(); };
        adapter_->on_log = [](const juce::String& line) { log(line); }; // issue #288: the cue device's life

        // The device opens after the window is shown (issue #8, ADR 0023):
        // one attempt per message-loop turn, each timed and logged.
        const std::unique_ptr<juce::XmlElement> saved = only_driver.isEmpty() ? settings_->load() : nullptr;
        adapter_->on_attempt = [](const platform::OpenAttempt& a) {
            log(juce::String("open attempt: ") + (a.saved ? "saved " : "") + "\"" + a.type + "\" \""
                + (a.output.isNotEmpty() ? a.output : a.input) + "\": " + (a.opened ? "opened" : "failed") + " in "
                + juce::String(a.ms, 1) + " ms"
                + (a.opened ? juce::String() : " (" + a.error.replace("\n", " ") + ")"));
        };
        adapter_->on_open_finished = [this](const juce::String& error) { device_opened(error); };

        // Inputs (issue #6): the input manager is the engine's only command
        // producer, on this (the message) thread.
        const juce::String write_mapping = args.getValueForOption("--write-default-mapping");
        if (write_mapping.isNotEmpty()) {
            const auto file = juce::File::getCurrentWorkingDirectory().getChildFile(write_mapping);
            log((platform::save_mapping_file(engine::default_mapping(), file) ? "wrote the default mapping to "
                                                                              : "could not write the default mapping to ")
                + file.getFullPathName());
        }
        const juce::String mapping_arg = args.getValueForOption("--mapping");
        const juce::File mapping_file = mapping_arg.isNotEmpty()
                                            ? juce::File::getCurrentWorkingDirectory().getChildFile(mapping_arg)
                                            : settings_->file().getSiblingFile("input-mapping.json");
        inputs_ = std::make_unique<platform::InputManager>(
            [engine = engine_.get()](const engine::Command& c) { return engine->push_command(c); },
            load_mapping(mapping_file));

        // The view model (issue #76): the engine event queue's single
        // consumer, and the screens' way to send commands. It sends them on
        // this thread, like the input manager.
        view_model_ = std::make_unique<ui::ViewModel>(
            *engine_, [engine = engine_.get()](const engine::Command& c) { return engine->push_command(c); });
        if (args.containsOption("--demo-spectrum")) {
            view_model_->use_demo_spectrum(); // issue #225: the spectrum's taps read a made-up mix
        }
        demo_rt_warning_ = args.containsOption("--demo-rt-warning"); // issue #388
        demo_device_ = args.containsOption("--demo-device");
        if (demo_device_) {
            view_model_->use_demo_device(); // issue #384: a made-up open device's CPU load
            log("--demo-device: the frame shows \"" + juce::String(ui::demo_device::name.data()) + "\" at "
                + juce::String(ui::demo_device::sample_rate, 0) + " Hz, "
                + juce::String(ui::demo_device::buffer_size) + " frames (no device opened for it)");
        }
        if (const int meter = args.getValueForOption("--meter").getIntValue(); meter == 3 || meter == 4) {
            (void)view_model_->set_beats_per_bar(static_cast<std::uint32_t>(meter)); // debug: the set's meter (ADR 0323)
        }

        // The screen frame (issue #76).
        FrameComponent::Options frame_options;
        frame_options.view = args.getValueForOption("--view") == "scenes" ? ui::View::scenes : ui::View::instrument;
        frame_options.visuals = !args.containsOption("--no-visuals");
        frame_options.opengl = !args.containsOption("--no-opengl");
        text_cache::set_enabled(!args.containsOption("--no-text-cache")); // issue #93
        layer_cache::set_enabled(!args.containsOption("--no-layer-cache")); // issue #204
        frame_options.fullscreen = args.containsOption("--fullscreen-visuals");
        frame_options.learn = args.containsOption("--learn");
        frame_options.measure_components = args.containsOption("--measure-components");
        if (const auto depth = args.getValueForOption("--measure-components"); depth.isNotEmpty()) {
            frame_options.measure_components_depth = depth.getIntValue();
        }
        frame_options.mappings = args.containsOption("--mappings");
        if (const auto arg = args.getValueForOption("--demo-learn"); arg.isNotEmpty()) { // issue #389: a part waiting
            if (auto target = ui::demo_learn::waiting_target(arg.toStdString())) {
                frame_options.demo_learn_target = std::move(*target);
                frame_options.demo_mapping = true;
            } else {
                log("--demo-learn: unknown state \"" + arg + "\" (waiting or waiting:<app action>)");
            }
        }
        if (args.containsOption("--demo-mappings")) { // issue #389: learned rows, nothing saved
            frame_options.mappings = true;
            frame_options.demo_mapping = true;
        }
        if (frame_options.demo_mapping) {
            log("--demo-learn / --demo-mappings: a made-up mapping for this session; nothing is saved to "
                + mapping_file.getFullPathName());
        }
        frame_options.licence = args.containsOption("--demo-licence"); // issue #210
        if (args.containsOption("--demo-about")) { // issue #401
            const auto tab = args.getValueForOption("--demo-about");
            frame_options.demo_about = tab.isNotEmpty() ? tab.toStdString() : std::string("about");
        }
        frame_options.demo_menu = args.getValueForOption("--demo-menu").toStdString(); // issue #382: logo, help
        frame_options.demo_set_name = args.getValueForOption("--demo-set-name").toStdString(); // issue #386
        frame_options.demo_recover = args.containsOption("--demo-recover");                    // issue #388
        frame_options.sounds = args.containsOption("--sounds");
        frame_options.sounds_mine = args.containsOption("--sounds-mine");
        frame_options.sounds_instruments = args.containsOption("--sounds-instruments"); // issue #245
        frame_options.save_sound = args.containsOption("--save-sound");
        frame_options.get_voices = args.containsOption("--get-voices"); // issue #394
        if (args.containsOption("--import")) { // issue #199
            frame_options.import_file =
                std::filesystem::path(args.getValueForOption("--import").toWideCharPointer());
        }
        frame_options.demo_tracks = args.containsOption("--demo-tracks");
        frame_options.demo_solo = args.containsOption("--demo-solo");
        demo_tracks_ = frame_options.demo_tracks;
        if (args.containsOption("--demo-sound-in")) {
            frame_options.demo_sound_in = ui::parse_sound_in_demo(args.getValueForOption("--demo-sound-in").toStdString());
            if (!frame_options.demo_sound_in) {
                log("--demo-sound-in: unknown phase \"" + args.getValueForOption("--demo-sound-in") + "\"");
            }
        }
        if (args.containsOption("--demo-shape")) { // issue #82
            frame_options.demo_shape = ui::parse_shape_demo(args.getValueForOption("--demo-shape").toStdString());
            if (!frame_options.demo_shape) {
                log("--demo-shape: unknown state \"" + args.getValueForOption("--demo-shape") + "\"");
            }
        }
        if (args.containsOption("--demo-keymap")) { // issue #201: the keymap editor on the demo keymap
            frame_options.demo_keymap = true;
            frame_options.demo_keymap_drag = args.getValueForOption("--demo-keymap") == "drag"; // issue #202
            frame_options.demo_shape = ui::parse_shape_demo("keymap");
        }
        if (args.containsOption("--demo-clip-bar")) { // issue #85
            frame_options.demo_clip_bar = ui::parse_clip_bar_demo(args.getValueForOption("--demo-clip-bar").toStdString());
            if (!frame_options.demo_clip_bar) {
                log("--demo-clip-bar: unknown state \"" + args.getValueForOption("--demo-clip-bar") + "\"");
            }
        }
        if (args.containsOption("--demo-track-fx")) { // issue #86
            frame_options.demo_track_fx = ui::parse_track_fx_demo(args.getValueForOption("--demo-track-fx").toStdString());
            if (!frame_options.demo_track_fx) {
                log("--demo-track-fx: unknown state \"" + args.getValueForOption("--demo-track-fx") + "\"");
            }
        }
        if (args.containsOption("--demo-panel-knobs")) { // issue #236
            frame_options.demo_panel_knobs = args.getValueForOption("--demo-panel-knobs").toStdString();
        }
        if (args.containsOption("--demo-master")) { // issue #87
            frame_options.demo_master = ui::parse_master_demo(args.getValueForOption("--demo-master").toStdString());
            if (!frame_options.demo_master) {
                log("--demo-master: unknown state \"" + args.getValueForOption("--demo-master") + "\"");
            }
        }
        demo_master_ = frame_options.demo_master.has_value();
        if (args.containsOption("--demo-modulators")) { // issue #120
            frame_options.demo_modulators =
                ui::parse_modulators_demo(args.getValueForOption("--demo-modulators").toStdString());
            if (!frame_options.demo_modulators) {
                log("--demo-modulators: unknown state \"" + args.getValueForOption("--demo-modulators") + "\"");
            }
        }
        if (args.containsOption("--demo-visuals")) { // issue #89
            frame_options.demo_visuals =
                ui::visuals::parse_demo(args.getValueForOption("--demo-visuals").toStdString());
            if (!frame_options.demo_visuals) {
                log("--demo-visuals: unknown state \"" + args.getValueForOption("--demo-visuals") + "\"");
            }
        }
        // The VISUALS choice (GIF, look, rate, ...) per machine until sets exist
        // (issue #89): next to the device settings.
        frame_options.visuals_settings = settings_->file().getSiblingFile("visuals.xml");
        if (args.containsOption("--demo-scenes")) { // issue #88
            frame_options.demo_scenes = ui::parse_scenes_demo(args.getValueForOption("--demo-scenes").toStdString());
            if (!frame_options.demo_scenes) {
                log("--demo-scenes: unknown state \"" + args.getValueForOption("--demo-scenes") + "\"");
            }
        }
        if (args.containsOption("--demo-chain")) { // issue #146
            frame_options.demo_chain = ui::parse_chain_demo(args.getValueForOption("--demo-chain").toStdString());
            if (!frame_options.demo_chain) {
                log("--demo-chain: unknown state \"" + args.getValueForOption("--demo-chain") + "\"");
            }
        }
        if (args.containsOption("--demo-export")) { // issue #160
            frame_options.demo_export = args.getValueForOption("--demo-export").toStdString();
            if (frame_options.demo_export != "open" && frame_options.demo_export != "render") {
                log("--demo-export: unknown state \"" + args.getValueForOption("--demo-export") + "\"");
                frame_options.demo_export.clear();
            } else if (!frame_options.demo_chain) {
                frame_options.demo_chain = ui::parse_chain_demo("playing");
            }
        }
        if (args.containsOption("--demo-from-set")) { // issue #450
            const auto s = args.getValueForOption("--demo-from-set").toStdString();
            if (s == "pick" || s == "browse" || s == "hear" || s == "confirm" || s == "copied") {
                frame_options.demo_from_set = s;
            } else {
                log("--demo-from-set: unknown state \"" + args.getValueForOption("--demo-from-set") + "\"");
            }
        }
        if (args.containsOption("--demo-hum")) { // issue #356
            frame_options.demo_hum = ui::parse_hum_demo(args.getValueForOption("--demo-hum").toStdString());
            if (!frame_options.demo_hum) {
                log("--demo-hum: unknown state \"" + args.getValueForOption("--demo-hum") + "\"");
            }
        }
        if (const auto folder = args.getValueForOption("--export-folder"); folder.isNotEmpty()) {
            frame_options.export_folder = std::filesystem::path(
                juce::File::getCurrentWorkingDirectory().getChildFile(folder).getFullPathName().toWideCharPointer());
        }
        if (args.containsOption("--demo-midi-fx")) { // issue #84
            frame_options.demo_midi_fx = ui::parse_midi_fx_demo(args.getValueForOption("--demo-midi-fx").toStdString());
            if (!frame_options.demo_midi_fx) {
                log("--demo-midi-fx: unknown state \"" + args.getValueForOption("--demo-midi-fx") + "\"");
            }
        }
        const int bottom = args.getValueForOption("--bottom").getIntValue();
        frame_options.bottom = bottom == 64    ? ui::BottomHeight::folded
                               : bottom == 400 ? ui::BottomHeight::grown
                                               : ui::BottomHeight::normal;
        int width = 1920;
        int height = 1080;
        // Issue #99: the window opens fitted to its monitor's work area, or
        // as it was left (window.xml). --size is exact; so is a snapshot or a
        // frame measurement without --size (1920 x 1080, as before), so their
        // pictures and numbers don't depend on the screen or the saved window.
        FrameWindow::Placement placement;
        if (const auto size = juce::StringArray::fromTokens(args.getValueForOption("--size"), "x", ""); size.size() == 2) {
            width = std::max(320, size[0].getIntValue());
            height = std::max(240, size[1].getIntValue());
            placement.exact = true;
        }
        // --capture-frames (issue #205): its flags, checked now (an error is logged and nothing is captured).
        const auto capture = parse_capture(args.getValueForOption("--capture-frames"),
                                           args.getValueForOption("--capture-count"),
                                           args.getValueForOption("--capture-fps"),
                                           juce::File::getCurrentWorkingDirectory());
        if (capture.error.isNotEmpty()) {
            log(capture.error);
        }
        placement.exact = placement.exact || args.getValueForOption("--snapshot").isNotEmpty()
                          || args.getValueForOption("--measure-frames").getDoubleValue() > 0.0
                          || capture.spec.has_value();
        placement.fullscreen = args.containsOption("--fullscreen");
        // A test run (exact, --fullscreen) neither restores nor saves the window.
        window_state_file_ = settings_->file().getSiblingFile("window.xml");
        save_window_state_ = !placement.exact && !placement.fullscreen;
        if (save_window_state_) {
            placement.saved = window_placement::load_state(window_state_file_);
        }
        // Issue #403: a test run's voices folder, before the frame lists the voices.
        if (const juce::String voices_arg = args.getValueForOption("--voices-folder"); voices_arg.isNotEmpty()) {
            set_voices_folder(std::filesystem::path(
                juce::File::getCurrentWorkingDirectory().getChildFile(voices_arg).getFullPathName().toWideCharPointer()));
        }
        main_window_ =
            std::make_unique<FrameWindow>(visible_name, *view_model_, frame_options, width, height, placement);
        main_window_->on_state_changed = [this] { save_window_state(); };
        auto& frame = main_window_->content();
        if (args.containsOption("--demo-settings")) {
            // Issue #388: inside the frame, on made-up drivers (its own engine
            // and adapter; nothing real is listed or opened).
            demo_settings_ = std::make_unique<DemoSettingsPicture>(visible_name);
            frame.addAndMakeVisible(*demo_settings_);
            log("--demo-settings: SETTINGS drawn in the frame on made-up devices (none opened)");
        }
        log_window_placement(placement);
        frame.on_first_paint = [] { log("window painted at " + since_start()); };
        frame.on_tick = [this](double now) {
            open_waiting_set();
            adapter_->poll(now);
            // Dropouts the driver reports (issue #79): each frame, so one in a
            // device's first second isn't seen after it (issue #319).
            view_model_->report_xruns(adapter_->xrun_count(), adapter_->prepares());
            // Four times a second.
            if (now - device_poll_ms_ >= 250.0) {
                device_poll_ms_ = now;
                // The device's inputs: an input source beyond them is lost (#80).
                // The outputs and the cue pair: MASTER's CUE (issue #87).
                // Issue #104: also the other output devices and the chosen one.
                if (!demo_master_) { // the demo sets its own
                    view_model_->report_outputs(cue_outputs_view(*adapter_));
                    post_cue_problem(adapter_->status());
                }
                // SETTINGS' CUE OUT in step with MASTER (issue #287).
                if (settings_window_ != nullptr && settings_window_->isVisible()) {
                    settings_window_->content().refresh_cue();
                }
                if (!demo_tracks_) { // the demo sets its own
                    const auto status = adapter_->status();
                    view_model_->report_input_channels(demo_device_ ? ui::demo_device::input_channels
                                                       : status.open ? status.input_channels
                                                                     : -1);
                }
                watch_input_permission();
            }
        };
        frame.on_open_settings = [this] { open_settings(); };
        frame.settings_shown = [this] { return settings_window_ != nullptr && settings_window_->isVisible(); }; // HELP (issue #366)
        // REPORT A BUG and OPEN LOG FOLDER (issue #382, ADR 0408): the driver type
        // (never the device's name), rate and buffer; the log file.
        frame.audio_info = [this] {
            ui::SystemInfo info;
            const auto status = adapter_->status();
            if (demo_device_) { // issue #384
                info.driver_type = std::string(ui::demo_device::driver_type);
                info.sample_rate = ui::demo_device::sample_rate;
                info.buffer_size = ui::demo_device::buffer_size;
            } else if (status.open) {
                info.driver_type = status.type_name.toStdString();
                info.sample_rate = status.sample_rate;
                info.buffer_size = status.buffer_size;
            }
            return info;
        };
        // ABOUT...'s RUNNING (issue #401, ADR 0421): the same, with the
        // device's names (shown to the musician, copied only by COPY) and
        // the MIDI inputs open.
        frame.running_info = [this] {
            ui::RunningInfo info;
            info.os = juce::SystemStats::getOperatingSystemName().toStdString();
            const auto status = adapter_->status();
            if (demo_device_) { // issue #384
                info.driver = std::string(ui::demo_device::driver_type);
                info.output_device = std::string(ui::demo_device::name);
                info.sample_rate = ui::demo_device::sample_rate;
                info.block_size = ui::demo_device::buffer_size;
            } else if (status.open) {
                info.driver = status.type_name.toStdString();
                info.output_device = status.output_device.toStdString();
                info.input_device = status.input_device.toStdString();
                info.sample_rate = status.sample_rate;
                info.block_size = status.buffer_size;
            }
            if (inputs_ != nullptr) {
                for (const auto& d : inputs_->devices()) {
                    if (d.source == "MIDI") {
                        info.midi_inputs.push_back(d.name.toStdString());
                    }
                }
            }
            return info;
        };
        frame.log_file = [this] { return logger_ != nullptr ? logger_->getLogFile() : juce::File(); };
        frame.on_open_utility = [this] { open_utility(); };
        // MASTER's CUE output picker (issue #87): the device adapter opens the
        // pair, or another output device (issue #104); saved with the device
        // settings.
        frame.master_tab().on_pick_cue = [this](const ui::OutputChoice& choice) { (void)pick_cue_output(choice); };
        log("window shown at " + since_start() + " (" + juce::String(frame.getWidth()) + "x"
            + juce::String(frame.getHeight()) + ", type " + theme::type_family() + ")");

        // The utility window (--utility): the old device setup and engine test
        // window, fed with the events the view model drains.
        if (args.containsOption("--utility")) {
            utility_window_ = std::make_unique<UtilityWindow>(visible_name, *engine_, *view_model_, *adapter_, *inputs_,
                                                              library_.get(), recent_.get(), clips_.get(), true,
                                                              main_window_.get());
            install_utility_tap();
            log("utility window shown at " + since_start() + " (" + utility_window_->getBounds().toString() + ")");
        }

        // The control gallery (--gallery, issue #77).
        const juce::String gallery_snapshot = args.getValueForOption("--gallery-snapshot");
        if (args.containsOption("--gallery") || gallery_snapshot.isNotEmpty()) {
            gallery_window_ = std::make_unique<GalleryWindow>(visible_name, main_window_.get(),
                                                              gallery_snapshot.isNotEmpty());
            log("control gallery shown: " + juce::String(gallery_window_->content().control_count()) + " controls");
        }

        // The instrument keys play wherever focus is in either window: one
        // keyboard source per window (the mapping is by key, not by source).
        inputs_->register_factory("keyboard", [this] {
            return std::make_unique<platform::ComputerKeyboardSource>(main_window_.get());
        });
        inputs_->register_factory("keyboard-utility", [this] {
            return std::make_unique<platform::ComputerKeyboardSource>(utility_window_.get());
        });
        inputs_->register_factory("keyboard-gallery", [this] {
            return std::make_unique<platform::ComputerKeyboardSource>(gallery_window_.get());
        });
        inputs_->register_factory("midi", [this] {
            // Issue #274: on Android every MIDI input is opened when it appears.
            return std::make_unique<platform::MidiInputSource>(
                std::make_unique<platform::DeviceManagerMidi>(adapter_->manager()), open_every_midi_input);
        });
        keyboard_ = inputs_->add_source("keyboard");
        if (utility_window_ != nullptr) {
            (void)inputs_->add_source("keyboard-utility");
        }
        if (gallery_window_ != nullptr) {
            (void)inputs_->add_source("keyboard-gallery");
        }
        (void)inputs_->add_source("midi");
        // SAVE SOUND (issue #194): <dir>\<category>\<name>.punk3sound (before
        // attach_inputs, which opens the box for --save-sound).
        if (const juce::String sounds_arg = args.getValueForOption("--sounds-folder"); sounds_arg.isNotEmpty()) {
            main_window_->content().set_sounds_folder(std::filesystem::path(
                juce::File::getCurrentWorkingDirectory().getChildFile(sounds_arg).getFullPathName().toWideCharPointer()));
        }
        // Issue #245: where packs install and the INSTRUMENTS tab lists them.
        if (const juce::String packs_arg = args.getValueForOption("--packs-folder"); packs_arg.isNotEmpty()) {
            main_window_->content().set_packs_folder(std::filesystem::path(
                juce::File::getCurrentWorkingDirectory().getChildFile(packs_arg).getFullPathName().toWideCharPointer()));
        }
        // Issue #394: where GET VOICES... reads the index (a test's, a staging copy).
        if (const juce::String index_arg = args.getValueForOption("--voices-index"); index_arg.isNotEmpty()) {
            main_window_->content().set_voices_index(
                index_arg.contains("://")
                    ? index_arg.toStdString()
                    : juce::File::getCurrentWorkingDirectory().getChildFile(index_arg).getFullPathName().toStdString());
        }
        main_window_->content().attach_inputs(*inputs_, mapping_file); // KEYS, learned controls, MIDI learn
        // SOUND IN (issue #81): takes, RECENT SOUNDS and files load into the selected track.
        main_window_->content().attach_sounds(*engine_, library_.get(), recent_.get());
        main_window_->content().attach_clips(clips_.get()); // KEEP and RECENT CLIPS in the CLIP BAR (#85)
        // SETS (issue #140): NEW, OPEN..., SAVE, SAVE AS... and the unsaved box.
        const juce::String sets_arg = args.getValueForOption("--sets-folder");
        const juce::File sets_folder =
            sets_arg.isNotEmpty() ? juce::File::getCurrentWorkingDirectory().getChildFile(sets_arg)
                                  : juce::File(juce::String(platform::app_folder(platform::AppFolder::sets).wstring().c_str()));
        // OPEN RECENT (issue #141): recent-sets.txt next to the device settings.
        const juce::File recent_sets = settings_->file().getSiblingFile("recent-sets.txt");
        // Autosave and recovery (issue #142): <base>\recovery next to the
        // device settings. A --quit-after run (snapshots, measurements) has
        // none: it neither offers a recovery file it didn't make, nor writes
        // or deletes one.
        SetSession::Recovery recovery;
        const bool test_run = args.getValueForOption("--quit-after").getDoubleValue() > 0.0 || capture.spec.has_value();
        if (!test_run) {
            recovery.folder = platform::RecoveryFiles::folder(
                std::filesystem::path(settings_->file().getParentDirectory().getFullPathName().toWideCharPointer()));
        }
        if (const double s = args.getValueForOption("--autosave-seconds").getDoubleValue(); s > 0.0) {
            recovery.interval_ms = s * 1000.0;
        }
        log(test_run ? juce::String("autosave and recovery: off (--quit-after)")
                     : "autosave every " + juce::String(recovery.interval_ms / 1000.0, 1) + " s to "
                           + juce::String(recovery.folder.wstring().c_str()));
        main_window_->content().attach_sets(*engine_, std::filesystem::path(sets_folder.getFullPathName().toWideCharPointer()),
                                            std::filesystem::path(recent_sets.getFullPathName().toWideCharPointer()),
                                            std::move(recovery));
        // EXPORT (issue #160): the panel's choices next to the device settings.
        main_window_->content().attach_export(std::filesystem::path(
            settings_->file().getSiblingFile("export-settings.txt").getFullPathName().toWideCharPointer()));
        // HUM TO CLIP (issue #356): the preview's choices, the same.
        main_window_->content().attach_hum(std::filesystem::path(
            settings_->file().getSiblingFile("hum-settings.txt").getFullPathName().toWideCharPointer()));
        // Issue #341: the set named on the command line opens with the first
        // frame (a recovery offer then waits for the next start, as when
        // OPEN... comes first); one that can't be read says so on the red line.
        log(juce::String("one running app: ")
            + (!one_instance_supported   ? "not on this platform (every run is on its own)"
               : !launch.single_instance() ? "no (a test run: --settings, --quit-after, --snapshot... )"
               : instance_->alone()         ? "no (no place to meet that only this user can open)"
                                           : "yes, as " + juce::String(launch.group())));
        if (args.containsOption("--demo-change")) { // debug: the dot, no box (autosave, issue #142)
            juce::Timer::callAfterDelay(800, [this] {
                if (view_model_ != nullptr) {
                    (void)view_model_->set_tempo(128.0);
                }
            });
        }
        if (args.containsOption("--demo-help-tap")) { // issue #387: the ? tap's message, no browser
            juce::Timer::callAfterDelay(1000, [this] {
                if (main_window_ != nullptr) {
                    main_window_->content().show_help_message();
                }
            });
        }
        if (args.containsOption("--demo-unsaved")) { // debug: the unsaved box over the frame
            // --demo-unsaved[=new|quit][:<n>] (issue #235): the box NEW asks
            // (default) or quitting asks, the highlight moved n to the right.
            const auto demo = args.getValueForOption("--demo-unsaved");
            const bool on_quit = demo.upToFirstOccurrenceOf(":", false, false) == "quit";
            const int right = std::max(0, demo.fromFirstOccurrenceOf(":", false, false).getIntValue());
            juce::Timer::callAfterDelay(800, [this, on_quit, right] {
                if (main_window_ != nullptr && main_window_->content().sets() != nullptr) {
                    (void)view_model_->set_tempo(128.0);
                    auto* sets = main_window_->content().sets();
                    if (on_quit) {
                        systemRequestedQuit();
                    } else {
                        sets->command(ui::SetCommand::new_set);
                    }
                    for (int i = 0; i < right && sets->prompt().asking(); ++i) {
                        (void)sets->prompt().keyPressed(juce::KeyPress(juce::KeyPress::rightKey));
                        (void)sets->prompt().keyStateChanged(false); // let go
                    }
                }
            });
        }

        if (gallery_snapshot.isNotEmpty()) {
            const auto file = juce::File::getCurrentWorkingDirectory().getChildFile(gallery_snapshot);
            juce::Timer::callAfterDelay(1500, [this, file] {
                if (gallery_window_ == nullptr) {
                    return;
                }
                auto& gallery = gallery_window_->content();
                log((gallery.save_snapshot(file) ? "gallery snapshot written to " : "could not write the gallery snapshot to ")
                    + file.getFullPathName());
                log("gallery paint (software renderer, " + juce::String(gallery.getWidth()) + "x"
                    + juce::String(gallery.getHeight()) + ", " + juce::String(gallery.control_count())
                    + " controls): " + juce::String(gallery.measure_paint(50), 3) + " ms per full repaint; one tile knob "
                    + juce::String(gallery.measure_control_paint(0, 2000), 4) + " ms, one modulated tile knob "
                    + juce::String(gallery.measure_control_paint(6, 2000), 4) + " ms");
            });
        }

        if (const auto snapshot = args.getValueForOption("--snapshot"); snapshot.isNotEmpty()) {
            const auto file = juce::File::getCurrentWorkingDirectory().getChildFile(snapshot);
            // --snapshot-delay=<ms> (issue #226): later than the default 1.5 s,
            // e.g. once a device has opened and sound is flowing.
            const int delay = std::max(1500, args.getValueForOption("--snapshot-delay").getIntValue());
            juce::Timer::callAfterDelay(delay, [this, file] {
                if (main_window_ != nullptr) {
                    log((main_window_->content().save_snapshot(file) ? "snapshot written to "
                                                                     : "could not write the snapshot to ")
                        + file.getFullPathName());
                }
            });
        }
        if (const auto snapshot = args.getValueForOption("--snapshot-gl"); snapshot.isNotEmpty()) { // issue #204
            const auto file = juce::File::getCurrentWorkingDirectory().getChildFile(snapshot);
            juce::Timer::callAfterDelay(1500, [this, file] {
                if (main_window_ != nullptr) {
                    const auto written = main_window_->content().save_gl_snapshot(file);
                    log(written.isNotEmpty() ? "GL snapshot written to " + written
                                             : "could not write the GL snapshot to " + file.getFullPathName());
                }
            });
        }
        if (capture.spec) { // issue #205: then quit
            juce::Timer::callAfterDelay(1500, [this, spec = *capture.spec] {
                if (main_window_ == nullptr) {
                    return;
                }
                log("capturing " + juce::String(spec.count) + " frames at " + juce::String(spec.fps, 3) + " fps to "
                    + spec.folder.getFullPathName());
                main_window_->content().capture_frames(spec, [this](const juce::String& text, bool) {
                    log(text);
                    log_summary();
                    quit(); // a test run: no unsaved box
                });
            });
        }
        if (const auto scroll = args.getValueForOption("--tracks-scroll"); scroll.isNotEmpty()) {
            juce::Timer::callAfterDelay(1000, [this, cells = scroll.getIntValue()] {
                if (main_window_ != nullptr) {
                    main_window_->content().tracks_row().scroll_to(static_cast<std::size_t>(std::max(0, cells)));
                }
            });
        }
        if (args.containsOption("--tracks-duplicate")) {
            juce::Timer::callAfterDelay(1000, [this] {
                if (main_window_ != nullptr) {
                    main_window_->content().tracks_row().perform({ui::RowActionKind::duplicate, 0}, true);
                }
            });
        }
        if (args.containsOption("--tracks-edit")) {
            juce::Timer::callAfterDelay(1000, [this] {
                if (main_window_ != nullptr) {
                    main_window_->content().tracks_row().perform({ui::RowActionKind::edit, 0}, true);
                }
            });
        }
        if (const double seconds = args.getValueForOption("--measure-frames").getDoubleValue(); seconds > 0.0) {
            juce::Timer::callAfterDelay(2000, [this, seconds] {
                if (main_window_ != nullptr) {
                    main_window_->content().measure_frames(seconds, [](const juce::String& line) { log(line); });
                }
            });
        }
        log(saved != nullptr
                ? "opening saved device settings from " + settings_->file().getFullPathName()
#if JUCE_WINDOWS
                : juce::String("no saved device settings: trying ASIO, WASAPI exclusive, WASAPI shared"));
#elif JUCE_LINUX
                : juce::String("no saved device settings: trying ALSA, then JACK"));
#elif JUCE_ANDROID
                : juce::String("no saved device settings: trying Oboe"));
#else
                : juce::String("no saved device settings: trying CoreAudio"));
#endif
        for (auto* type : adapter_->manager().getAvailableDeviceTypes()) {
            log("driver type \"" + type->getTypeName() + "\": " + type->getDeviceNames(false).joinIntoString(", "));
        }
        adapter_->open_async(saved.get());

        if (args.containsOption("--play-test-note")) {
            juce::Timer::callAfterDelay(500, [this] { press_test_key(true); });
            juce::Timer::callAfterDelay(1500, [this] { press_test_key(false); });
        }
        const double quit_after = args.getValueForOption("--quit-after").getDoubleValue();
        if (quit_after > 0.0) {
            juce::Timer::callAfterDelay(juce::roundToInt(quit_after * 1000.0), [this] {
                log_summary();
                quit(); // a test run: no unsaved box
            });
        }
    }

    void shutdown() override
    {
        instance_.reset(); // a later start is the first again
        save_settings();
        save_window_state();
        if (main_window_ != nullptr) {
            main_window_->content().detach_inputs();
            main_window_->content().detach_sounds();
            main_window_->content().attach_clips(nullptr);
            main_window_->content().detach_sets(); // a save in flight is written first
        }
        settings_window_.reset();
        demo_settings_.reset();
        inputs_.reset();     // stops the sources (key listener, MIDI callback) and releases held notes
        keyboard_ = nullptr;
        if (view_model_ != nullptr) {
            view_model_->set_event_tap({});
        }
        utility_window_.reset();
        gallery_window_.reset();
        main_window_.reset(); // stops draining events
        view_model_.reset();
        adapter_.reset();     // closes the device: no more callbacks
        engine_.reset();
        if (library_ != nullptr) {
            if (const auto w = library_->last_write()) {
                log("last take write: " + juce::String(w->describe()));
            }
            library_.reset(); // writes what is still queued
        }
        if (recent_ != nullptr) {
            const auto open = recent_->last_open();
            log("recent sounds: " + juce::String(static_cast<int>(recent_->size())) + " entries; opened in "
                + juce::String(open.milliseconds, 1) + " ms" + (open.rebuilt ? " (rebuilt: " + juce::String(open.why) + ")" : juce::String()));
            recent_.reset(); // after the library, whose last writes it hears
        }
        if (clips_ != nullptr) {
            const auto open = clips_->last_open();
            log("recent clips: " + juce::String(static_cast<int>(clips_->size())) + " entries; opened in "
                + juce::String(open.milliseconds, 1) + " ms" + (open.rebuilt ? " (rebuilt: " + juce::String(open.why) + ")" : juce::String()));
            clips_.reset(); // writes what is still queued
        }
        juce::Logger::setCurrentLogger(nullptr);
        logger_.reset();
    }

    // macOS (issue #344): the files the Finder asks the app to open, the one
    // it was started with among them. Nothing else calls this: another start
    // comes through InstanceLink, not JUCE.
    void anotherInstanceStarted(const juce::String& files) override
    {
        another_start(ui::parse_opened_files(files.toStdString()));
    }

    // Issue #341 (ADR 0371): a later start handed its command line over
    // (InstanceLink), or macOS passed a file (Finder). With a set file it
    // opens (unsaved changes asked first), once the app has started; either
    // way the frame comes to the front, as far as the OS lets it.
    void another_start(const ui::Launch& launch)
    {
        log("another start: " + (launch.set_file.empty() ? juce::String("to the front") : "a set"));
        bring_to_front();
        if (launch.set_file.empty()) {
            return;
        }
        if (const auto set = outside_sets_.arrive({launch.set_file, launch.ignored})) {
            open_set_from_outside(*set);
        } else {
            log("still starting: the set is kept until it can open");
        }
    }

    // Each frame: a set that arrived while the app started, once it can open.
    void open_waiting_set()
    {
        if (!outside_sets_.starting() || main_window_ == nullptr || main_window_->content().sets() == nullptr) {
            return;
        }
        if (const auto set = outside_sets_.frame(main_window_->content().sets()->busy())) {
            open_set_from_outside(*set);
        }
    }

    // A set from outside the app (issue #341, ADR 0371): the command line,
    // another start, the OS's file association (#343-#345). Through
    // the unsaved box, as OPEN... (SetSession::open_from_outside, which a
    // drop on the frame, #342, calls too).
    void open_set_from_outside(const ui::OutsideSet& set)
    {
        const std::string note = ui::drop_ignored_note(set.ignored);
        log("opening a set from outside: " + juce::String(set.file.wstring().c_str())
            + (note.empty() ? juce::String() : " (" + juce::String(note) + ")"));
        if (main_window_ != nullptr && main_window_->content().sets() != nullptr) {
            (void)main_window_->content().sets()->open_from_outside(set.file, note);
        }
    }

    // Windows, Linux (issue #365, #345): one runs but doesn't answer. No second
    // app on the same devices, so this start ends; the player hears why.
    static void say_no_answer_and_quit(const ui::Launch& launch)
    {
        const juce::String problem = visible_name + " is running but doesn't answer";
        std::cerr << problem << (launch.set_file.empty() ? "" : "; the set was not opened") << std::endl;
        juce::JUCEApplicationBase::getInstance()->setApplicationReturnValue(1);
        if (launch.independent) {
            quit(); // a test run: nobody to press OK
            return;
        }
        juce::AlertWindow::showAsync(juce::MessageBoxOptions()
                                         .withIconType(juce::MessageBoxIconType::WarningIcon)
                                         .withTitle(visible_name)
                                         .withMessage(problem + ". Try again, or close it first.")
                                         .withButton("OK"),
                                     [](int) { quit(); });
    }

    void bring_to_front()
    {
        if (main_window_ == nullptr) {
            return;
        }
        if (main_window_->isMinimised()) {
            main_window_->setMinimised(false);
        }
        main_window_->toFront(true);
        main_window_->content().grabKeyboardFocus();
    }

    // The window's close, Alt+F4 (issue #140): unsaved changes ask first.
    void systemRequestedQuit() override
    {
        if (main_window_ == nullptr) {
            quit();
            return;
        }
        main_window_->content().request_quit([] {
            if (auto* app = juce::JUCEApplicationBase::getInstance()) {
                app->quit();
            }
        });
    }

private:
    static engine::Mapping load_mapping(const juce::File& file)
    {
        if (!file.existsAsFile()) {
            log("input mapping: built-in default (" + file.getFullPathName() + " does not exist)");
            return engine::default_mapping();
        }
        auto result = platform::load_mapping_file(file);
        for (const auto& problem : result.problems) {
            log("input mapping " + file.getFullPathName() + ": " + problem);
        }
        if (!result.mapping) {
            log("input mapping: built-in default (could not read " + file.getFullPathName() + ")");
            return engine::default_mapping();
        }
        log("input mapping: " + file.getFullPathName() + " (" + juce::String(result.mapping->bindings.size())
            + " bindings)");
        return engine::upgrade_mapping(std::move(*result.mapping)); // issue #375: the old number-key scenes
    }

    void install_utility_tap()
    {
        view_model_->set_event_tap([this](const engine::Event& e) {
            if (utility_window_ != nullptr) {
                utility_window_->content().handle_event(e);
            }
        });
        // Issue #465: the utility window's set edits are steps (or NotAStep), as
        // the frame's: a change outside one asserts in debug, as anywhere.
    }

    // The utility window from the set menu (issue #79): opened once, then shown.
    void open_utility()
    {
        if (utility_window_ == nullptr) {
            utility_window_ = std::make_unique<UtilityWindow>(visible_name, *engine_, *view_model_, *adapter_, *inputs_,
                                                              library_.get(), recent_.get(), clips_.get(), false,
                                                              main_window_.get());
            install_utility_tap();
            (void)inputs_->add_source("keyboard-utility");
            log("utility window shown from the set menu");
        }
        utility_window_->setVisible(true);
        utility_window_->toFront(true);
    }

    // SETTINGS from the set menu (issue #79): the device, MIDI inputs, CUE OUT.
    // Issue #274: the first time a track takes its sound from an input (SOUND
    // IN needs the input), the input permission is asked for (Android; granted
    // elsewhere). The UI tick, four times a second.
    void watch_input_permission()
    {
        if (input_permission_ == nullptr || view_model_ == nullptr
            || input_permission_->state() != platform::InputPermission::State::not_asked) {
            return;
        }
        const auto& tracks = view_model_->state().tracks;
        const bool wants_input = std::any_of(tracks.begin(), tracks.end(), [](const ui::TrackView& t) {
            return t.source.kind == engine::SourceKind::input;
        });
        if (wants_input) {
            log("input permission: SOUND IN needs the input; asking");
            (void)input_permission_->need();
        }
    }

    // A CUE OUT pick, from MASTER's picker or SETTINGS (issue #287): the
    // device adapter opens the pair or the other output device; an error on
    // the bar; MASTER and SETTINGS show it; saved with the device settings.
    juce::String pick_cue_output(const ui::OutputChoice& choice)
    {
        const auto error = pick_cue(*adapter_, choice);
        if (error.isNotEmpty() && main_window_ != nullptr) {
            // A device's error is its cue problem: shown now, also when it is the one shown before.
            const auto text = choice.is_device() ? error.toUpperCase() : "CUE: " + error.toUpperCase();
            main_window_->content().post_message(text, ui::MessageKind::failure);
            cue_problem_watch_.shown(cue_problem_text(adapter_->status()));
        }
        log("cue " + juce::String(juce::CharPointer_UTF8(choice.name.c_str()))
            + (error.isNotEmpty() ? ": " + error : juce::String()));
        if (!demo_master_) {
            view_model_->report_outputs(cue_outputs_view(*adapter_));
        }
        if (settings_window_ != nullptr) {
            settings_window_->content().refresh_cue();
        }
        save_settings();
        return error;
    }

    void open_settings()
    {
        if (settings_window_ == nullptr) {
            settings_window_ = std::make_unique<SettingsWindow>(visible_name, *adapter_, main_window_.get());
            // CUE OUT (issue #287): MASTER's pick, saved the same way.
            settings_window_->content().on_pick_cue = [this](const ui::OutputChoice& choice) {
                return pick_cue_output(choice);
            };
            settings_window_->on_close = [this] {
                if (main_window_ != nullptr) {
                    main_window_->toFront(true);
                    main_window_->content().grabKeyboardFocus();
                }
            };
        }
        settings_window_->setVisible(true);
        settings_window_->toFront(true);
    }

    // A synthetic press of key H through the keyboard source's own path
    // (mapping included), for smoke runs.
    void press_test_key(bool down)
    {
        if (inputs_ == nullptr || keyboard_ == nullptr) {
            return;
        }
        const double now = platform::input_clock_seconds();
        inputs_->post(*keyboard_, down ? engine::ControlEvent::press("key:H", 1.0f, now)
                                       : engine::ControlEvent::release("key:H", now));
    }

    // The automatic choice (or the saved device) is open, or nothing opened.
    void device_opened(const juce::String& error)
    {
        if (error.isNotEmpty()) {
            log("open failed: " + error);
        }
        log((adapter_->status().open ? "device opened at " : "opening ended at ") + since_start());
        // --demo-device (issue #384): as if a device were open, no message.
        const auto message = ui::demo_device::opened_message(adapter_->status().open, demo_device_);
        if (!message.empty() && main_window_ != nullptr) {
            main_window_->content().post_message(juce::String(message.data(), message.size()),
                                                 ui::MessageKind::failure);
        }
        if (demo_rt_warning_ && main_window_ != nullptr) {
            // Issue #388: the bar's line as Linux says it, on any platform.
            main_window_->content().post_message(platform::demo_rt_notice().bar, ui::MessageKind::info);
        }
        juce::StringArray midi_inputs;
        for (const auto& info : juce::MidiInput::getAvailableDevices()) {
            midi_inputs.add(info.name
                            + (adapter_->manager().isMidiInputDeviceEnabled(info.identifier) ? " (on)" : " (off)"));
        }
        log("MIDI inputs: " + (midi_inputs.isEmpty() ? juce::String("none") : midi_inputs.joinIntoString(", ")));
    }

    void device_changed()
    {
        const auto status = adapter_->status();
        // A device lost or a driver error: one red line in the bar (issue #79).
        if (status.problem != last_problem_) {
            last_problem_ = status.problem;
            if (status.problem.isNotEmpty() && main_window_ != nullptr) {
                main_window_->content().post_message("AUDIO: " + status.problem, ui::MessageKind::failure);
            }
        }
        post_cue_problem(status);
        if (settings_window_ != nullptr) {
            settings_window_->content().refresh_cue();
        }
        const juce::String now = describe(adapter_->status());
        if (now != last_logged_status_) {
            log(now);
            last_logged_status_ = now;
        }
        // Issue #267 (Linux): the audio thread's real-time priority, said once
        // in the log; without it, once a session on the bar (info: it plays).
        // Android (issue #279): the log only, no fix to point to.
        if (const auto line = rt_notice_watch_.log_line(status.rt_priority); line.isNotEmpty()) {
            log(line);
        }
        if (main_window_ != nullptr) {
            if (const auto bar = rt_notice_watch_.bar_message(status.rt_priority); bar.isNotEmpty()) {
                main_window_->content().post_message(bar, ui::MessageKind::info);
            }
        }
        if (utility_window_ != nullptr) {
            utility_window_->content().refresh_status();
            // While opening, the next attempt may block the message thread for
            // seconds (an absent ASIO driver): show what it is trying first.
            if (auto* peer = utility_window_->getPeer(); peer != nullptr && adapter_->opening()) {
                peer->performAnyPendingRepaintsNow();
            }
        }
        save_settings();
    }

    // Issue #104: the cue device lost or failing (cued tracks are then on
    // MAIN): one red line in the bar, once per new problem.
    void post_cue_problem(const platform::DeviceStatus& status)
    {
        const auto text = cue_problem_watch_.update(cue_problem_text(status));
        if (!text.empty() && main_window_ != nullptr) {
            main_window_->content().post_message(juce::String(juce::CharPointer_UTF8(text.c_str())),
                                                 ui::MessageKind::failure);
        }
    }

    // Only what the player chose is saved; an automatic choice is not.
    void save_settings()
    {
        if (adapter_ == nullptr || settings_ == nullptr) {
            return;
        }
        if (auto state = adapter_->state()) {
            if (!settings_->save(*state)) {
                log("could not save device settings to " + settings_->file().getFullPathName());
            }
        }
    }

    // Issue #99: the frame's bounds, state and frame (title bar, borders), and
    // the monitor's work area it was fitted to.
    void log_window_placement(const FrameWindow::Placement& placement)
    {
        if (main_window_ == nullptr) {
            return;
        }
        const auto m = window_placement::monitors();
        const auto frame = window_placement::frame_of(*main_window_);
        const auto state = main_window_->window_state();
        const auto b = main_window_->getBounds();
        juce::String line;
        line << "frame window: " << b.getWidth() << "x" << b.getHeight() << " at " << b.getX() << "," << b.getY()
             << (placement.exact ? " (exact)" : placement.saved ? " (restored)" : " (first run: fitted)")
             << (state.fullscreen ? " full-screen" : "") << (state.maximised ? " maximised" : "") << "; restored "
             << state.bounds.w << "x" << state.bounds.h << " at " << state.bounds.x << "," << state.bounds.y
             << "; native frame " << frame.top << "/" << frame.left << "/" << frame.bottom << "/" << frame.right;
        for (std::size_t i = 0; i < m.work_areas.size(); ++i) {
            const auto& w = m.work_areas[i];
            line << "; work area " << static_cast<int>(i) << (i == m.primary ? " (primary) " : " ") << w.w << "x"
                 << w.h << " at " << w.x << "," << w.y;
        }
        log(line);
    }

    void save_window_state()
    {
        if (!save_window_state_ || main_window_ == nullptr) {
            return;
        }
        if (!window_placement::save_state(window_state_file_, main_window_->window_state())) {
            log("could not save the window state to " + window_state_file_.getFullPathName());
        }
    }

    void log_summary()
    {
        const auto& s = view_model_->state();
        juce::String line;
        line << "summary: callbacks=" << static_cast<juce::int64>(adapter_->callbacks())
             << " prepares=" << static_cast<juce::int64>(adapter_->prepares())
             << " view_model_events=" << static_cast<juce::int64>(s.events)
             << " cpu_last=" << juce::String(100.0 * s.cpu.last, 2) << "% cpu_worst_1s="
             << juce::String(100.0 * s.cpu.worst, 2) << "% voices=" << static_cast<int>(s.cpu.voices)
             << " dropped_events=" << static_cast<juce::int64>(engine_->dropped_events())
             << " cpu_level=" << static_cast<int>(s.cpu.monitor.level()) << " overruns="
             << static_cast<juce::int64>(s.cpu.overruns) << " xruns="
             << (s.cpu.xruns_reported ? juce::String(static_cast<juce::int64>(s.cpu.xruns)) : juce::String("n/a"));
        if (utility_window_ != nullptr) {
            const auto& r = utility_window_->content().readout();
            juce::String levels;
            for (std::size_t c = 0; c < 4; ++c) {
                levels << (c > 0 ? ", " : "") << juce::String(r.input_max[c], 4);
            }
            line << " | utility: cpu_events=" << static_cast<juce::int64>(r.cpu_events)
                 << " cpu_peak=" << juce::String(100.0 * r.cpu_peak_ever, 2)
                 << "% input_events=" << static_cast<juce::int64>(r.input_events)
                 << " input_peak_max[0..3]=" << levels << " voices_max=" << static_cast<int>(r.voices_max);
        }
        log(line);
        const auto in = inputs_->stats();
        juce::String input_line;
        input_line << "inputs: events=" << static_cast<juce::int64>(in.events)
                   << " commands=" << static_cast<juce::int64>(in.commands)
                   << " dropped_commands=" << static_cast<juce::int64>(in.dropped_commands)
                   << " dropped_events=" << static_cast<juce::int64>(in.dropped_events)
                   << " held=" << static_cast<int>(inputs_->mapper().held_count());
        for (auto* source : inputs_->sources()) {
            const auto l = inputs_->latency(*source);
            input_line << " | " << source->name() << ": n=" << static_cast<juce::int64>(l.count)
                       << " event->command mean=" << juce::String(l.mean_ms(), 4)
                       << " ms max=" << juce::String(l.max_ms, 4) << " ms";
        }
        for (const auto& d : inputs_->devices()) {
            input_line << " | device: " << d.source << " \"" << d.name << "\"";
        }
        log(input_line);
        log(describe(adapter_->status()));
    }

    std::unique_ptr<InstanceLink> instance_; // issue #341: the first start's lock and listener
    ui::OutsideSets outside_sets_;           // issue #344: a set that arrives while the app starts
    std::unique_ptr<platform::SettingsFile> settings_;
    std::unique_ptr<platform::HomeTildeFileLogger> logger_;
    std::unique_ptr<platform::ClipLibrary> clips_;   // KEEP and RECENT CLIPS (issue #38)
    std::unique_ptr<platform::RecentSounds> recent_; // outlives the library (its listener)
    std::unique_ptr<platform::TakeLibrary> library_; // outlives the engine (its take sink)
    std::unique_ptr<engine::Engine> engine_;
    std::unique_ptr<platform::AudioDeviceAdapter> adapter_;
    std::unique_ptr<platform::InputPermission> input_permission_; // issue #274: RECORD_AUDIO on Android
    std::unique_ptr<ui::ViewModel> view_model_;       // the engine event queue's single consumer (issue #76)
    std::unique_ptr<FrameWindow> main_window_;
    std::unique_ptr<UtilityWindow> utility_window_;   // --utility only
    std::unique_ptr<GalleryWindow> gallery_window_;   // --gallery only
    std::unique_ptr<SettingsWindow> settings_window_; // the set menu's SETTINGS (issue #79)
    std::unique_ptr<DemoSettingsPicture> demo_settings_; // --demo-settings (issue #388)
    bool demo_rt_warning_ = false;                       // --demo-rt-warning (issue #388)
    double device_poll_ms_ = 0.0;
    bool demo_tracks_ = false; // --demo-tracks: the row's demo sets the inputs
    bool demo_master_ = false; // --demo-master: its demo sets the outputs
    bool demo_device_ = false; // --demo-device (issue #384): as if a device were open
    ui::CueProblemWatch cue_problem_watch_; // issue #104
    std::unique_ptr<platform::InputManager> inputs_; // destroyed first (see shutdown)
    platform::InputSource* keyboard_ = nullptr;      // owned by inputs_
    juce::String last_logged_status_;
    juce::String last_problem_;
    platform::RtNoticeWatch rt_notice_watch_; // issue #267
    juce::File window_state_file_;   // window.xml next to the device settings (issue #99)
    bool save_window_state_ = false; // not for a test run (--size, --snapshot, --fullscreen)
};

} // namespace
} // namespace pun::app

START_JUCE_APPLICATION(pun::app::Application)
