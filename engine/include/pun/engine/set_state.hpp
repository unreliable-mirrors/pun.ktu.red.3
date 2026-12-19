// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// A set's state (issue #135, ADR 0166): everything that changes what plays
// or how it sounds, as plain values, for saving and opening sets. The
// engine hands one out (Engine::capture_set) and takes one in
// (Engine::restore_set); platform/ reads and writes it as a .punk3 file
// (SetFile). No I/O and no JUCE here (ADR 0001).
//
// One section per domain, in the struct and in set.json alike:
//   transport   the tempo and metre (issue #135)
//   tracks      each track's sounds A and B and its zone settings (issue #136)
//   channels    each track's Level, Pan, MUTE, compressor, TRACK FX
//               and MIDI FX (issue #137)
//   master      the master COMP, LIMIT and fader
//   clips       every clip in the clip store, by id: its notes, length,
//               STEP view, launch quantize, rows and LINKED (issue #138)
//   scenes      every scene, in order, by id: its slots (the clip lanes,
//               one clip id per track), length and quantize
//   chain       the SONG CHAIN: its steps (scene, length, repeat) and LOOP
//               (issue #144)
//   modulators  the 16 modulators and their assignments (issue #139)
// Later issues add theirs next to it. Each section
// has its defaults (an empty set) and its ranges; clamp_set_state() pulls
// every value into range, as a value from MIDI would be.
//
// Samples are held as the engine's immutable samples (shared, ADR 0003): a
// capture copies pointers, not audio. Only what the player set is held;
// what the engine derives from it (the shaped render, its readouts, the
// detected root, the pitch caches) is worked out again on restore, off the
// audio thread, through the normal publish path.

#include <pun/engine/add_last.hpp>
#include <pun/engine/amp_envelope.hpp>
#include <pun/engine/clip.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/fx_chain.hpp>
#include <pun/engine/loop.hpp>
#include <pun/engine/speech_sound.hpp>
#include <pun/engine/master_limiter.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/scene.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/engine/track_compressor.hpp>
#include <pun/engine/voice_filter.hpp>
#include <pun/engine/fm.hpp>
#include <pun/engine/pitch_env.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace pun::engine {

// set.json's "format": the newest this build writes and reads. 2 (ADR 0323):
// clip and scene lengths in "beats"; a format 1 set's "bars" read as 4 beats
// each (format 1 had 4/4 only).
inline constexpr int set_format = 2;
// A saved sound's sound.json "format" (issue #194): it holds no clips or
// scenes, so it stays 1 and older builds still open it. Read as set.json.
inline constexpr int sound_format = 1;

// The tempo range a set holds: the top bar's (ADR 0070).
inline constexpr double set_tempo_min_bpm = 20.0;
inline constexpr double set_tempo_max_bpm = 300.0;
static_assert(set_tempo_min_bpm == SceneContents::min_tempo_bpm && set_tempo_max_bpm == SceneContents::max_tempo_bpm);
// The metre: beats per bar, and the note value of a beat (a power of two).
inline constexpr std::uint32_t set_beats_per_bar_min = 1;
inline constexpr std::uint32_t set_beats_per_bar_max = 16;
inline constexpr std::uint32_t set_beat_unit_min = 1;
inline constexpr std::uint32_t set_beat_unit_max = 16;

struct SetTransport {
    double tempo_bpm = 120.0;
    std::uint32_t beats_per_bar = 4;
    std::uint32_t beat_unit = 4;
    // The project's launch quantize (issue #138; Engine::set_launch_quantize):
    // bar, beat or immediate (project reads as bar).
    LaunchQuantize launch_quantize = LaunchQuantize::bar;
    // + ADD LAST's length for a new clip (ADR 0404, issue #372;
    // Engine::add_last_bars): 1, 2, 4 or 8 bars (anything else reads as 2).
    std::uint32_t add_last_bars = add_last_default_bars;

    bool operator==(const SetTransport&) const = default;
};

// The most tracks a set holds (more are dropped by clamp_set_state; an
// engine with fewer tracks ignores the rest on restore).
inline constexpr std::size_t set_tracks_max = 256;
// The fine tune a set's root holds, in cents either way.
inline constexpr double set_fine_tune_max_cents = 100.0;

// True if both are the same audio: the same sample, or equal rates,
// channels and bits (nullptr only equals nullptr).
[[nodiscard]] bool same_audio(const std::shared_ptr<const Sample>& a, const std::shared_ptr<const Sample>& b) noexcept;

// One of a track's sounds, A or B (SamplerZone's fields for A, SamplerSound
// for B), as the player set it.
struct SetSound {
    // The audio: with `shaped`, the source (kept whole; S/E and the time
    // apply to it); else the sample, played as given. nullptr: no sound.
    std::shared_ptr<const Sample> audio;
    bool shaped = false;
    SoundShape shape; // S/E, time mode and speed (with `shaped`)
    ZoneLoop loop;    // the loop and its X-Fade
    // The root as given: an unshaped sound plays from it; a shaped one
    // until its key is detected (the detected root itself is derived: the
    // analysis runs again on restore).
    std::uint8_t root_key = 60;
    double fine_tune_cents = 0.0;
    // A root set by hand (shaped sounds only; Engine::set_root): wins over
    // the detection. `hand_pitch` (a fractional note) was set at the
    // varispeed `hand_semitones`; the root moves with the varispeed from
    // there. Without it both keep their defaults.
    bool root_by_hand = false;
    double hand_pitch = 60.0;
    double hand_semitones = 0.0;
    // An oscillator (issue #168, ADR 0191): with osc.on() the sound is the
    // oscillator, held instead of the audio (clamp_set_state empties the
    // sample fields).
    OscSettings osc;
    // Slicing (issue #183, ADR 0209): the PLAY mode, the markers (source
    // frames), ONE-SHOT and CHOKE. A set without them is KEYS. clamp_set_state
    // sorts the markers, drops repeats and negatives, keeps the first 64.
    SoundSlices slices;
    // A KEYMAP (issue #196, ADR 0223, keymap.hpp): its zones, each with its
    // own sample. Not empty (and the oscillator off), the sound is the
    // keymap, held instead of the audio (clamp_set_state empties the sample
    // fields; a zone without a sample is dropped, past 256 the rest).
    std::vector<KeymapZone> keymap;
    // SPEECH (issue #350, ADR 0374, speech_sound.hpp): with speech.on (and the
    // oscillator off) the sound says words, held instead of the audio and the
    // keymap (clamp_set_state empties them). `speech_renders`: the rendered
    // speech of its texts (its default, the clips'), by text: kept in the set,
    // so it sounds the same without the speech library.
    SpeechSettings speech;
    std::vector<SpeechRender> speech_renders;
    // Its CORRECT (issue #351); its OCT and cents are osc.oct and osc.cents.
    SpeechControls speech_controls;

    // The audio compares by content (same_audio), the rest by value.
    friend bool operator==(const SetSound& x, const SetSound& y) noexcept
    {
        return same_audio(x.audio, y.audio) && x.shaped == y.shaped && x.shape == y.shape && x.loop == y.loop &&
               x.root_key == y.root_key && x.fine_tune_cents == y.fine_tune_cents &&
               x.root_by_hand == y.root_by_hand && x.hand_pitch == y.hand_pitch &&
               x.hand_semitones == y.hand_semitones && x.osc == y.osc && x.slices == y.slices &&
               same_keymap(x.keymap, y.keymap) && x.speech == y.speech && x.speech_renders == y.speech_renders &&
               x.speech_controls == y.speech_controls;
    }

private:
    [[nodiscard]] static bool same_keymap(const std::vector<KeymapZone>& x, const std::vector<KeymapZone>& y) noexcept
    {
        if (x.size() != y.size()) {
            return false;
        }
        for (std::size_t i = 0; i < x.size(); ++i) {
            KeymapZone a = x[i];
            KeymapZone b = y[i];
            if (!same_audio(a.sample, b.sample)) {
                return false;
            }
            a.sample = b.sample = nullptr;
            if (!(a == b)) {
                return false;
            }
        }
        return true;
    }
};

// A track's instrument: its sounds and the zone's settings that apply to
// both (SamplerZone).
struct SetTrack {
    SetSound a;
    SetSound b;
    AmpEnvelopeSettings amp;
    FilterSettings filter;
    FmSettings fm; // issue #170 (ADR 0192): AMOUNT 0, off, unless the set has "fm"
    PitchEnvSettings pitch_env; // issue #333 (ADR 0367): AMOUNT 0, off, unless the set has "pitch_env"
    ResamplerKind resampler = ResamplerKind::sinc;
    bool may_play_uncached = true;
    PlayDirection direction = PlayDirection::forward;   // sound A's
    PlayDirection b_direction = PlayDirection::forward; // sound B's (issue #442)
    // Issue #443 (ADR 0466 item 9): the tape per sound, A's and B's (a set
    // from before them gives B A's: the set file's "tape" is A's, "tape_b" B's).
    TapeLength tape;
    TapeLength tape_b;
    int b_offset_semitones = 0;
    float balance = 0.5f;

    bool operator==(const SetTrack&) const = default;
    [[nodiscard]] bool empty() const noexcept { return *this == SetTrack{}; }
};

// ---- the mixer and FX (issue #137) ----------------------------------------
//
// What the player set, through the Engine's setters: the base values (what
// modulation adds to, issue #139, is not here), never a meter, a readout or
// a ramp's position. dB levels may be -inf (a fader all the way
// down).

// The parameters' defaults, by their enums (the info tables').
[[nodiscard]] std::array<float, comp_param_count> default_comp_params() noexcept;
[[nodiscard]] std::array<float, limit_param_count> default_limit_params() noexcept;

// A track compressor, or the master's (TrackCompressor).
struct SetCompressor {
    bool on = false;
    bool auto_makeup = false;
    std::array<float, comp_param_count> params = default_comp_params(); // by CompParam

    bool operator==(const SetCompressor&) const = default;
};

// A TRACK FX slot (FxChain). An empty slot (type none) holds the defaults.
struct SetFxSlot {
    EffectType type = EffectType::none;
    bool on = true;
    float mix = 1.0f;
    std::array<float, effect_param_count> params{}; // the type's, by index
    std::uint8_t rate_source = 0; // 0..15 (M1..M16): Rate MOD's (issue #302); 0 for types without one

    bool operator==(const SetFxSlot&) const = default;
};

struct SetFxChain {
    std::array<SetFxSlot, fx_slot_count> slots{};
    bool bypass = false;

    bool operator==(const SetFxChain&) const = default;
};

// A MIDI FX slot (MidiFxChain). An empty slot holds the defaults.
struct SetMidiFxSlot {
    MidiFxType type = MidiFxType::none;
    bool on = true;
    std::array<float, midi_fx_param_count> params{}; // the type's, by index

    bool operator==(const SetMidiFxSlot&) const = default;
};

struct SetMidiFxChain {
    std::array<SetMidiFxSlot, midi_fx_slot_count> slots{};
    bool bypass = false;

    bool operator==(const SetMidiFxChain&) const = default;
};

// A track's channel strip: Level, Pan, MUTE, SOLO (issue #176), VARI (issue #296),
// the compressor, TRACK FX and MIDI FX.
struct SetChannel {
    float level_db = 0.0f; // -inf to +6
    float pan = 0.0f;      // -1 to +1
    bool mute = false;
    bool solo = false;
    float vari = 1.0f; // ADR 0340: the track's live speed, 0.25 to 4
    SetCompressor comp;
    SetFxChain fx;
    SetMidiFxChain midi_fx;

    bool operator==(const SetChannel&) const = default;
    [[nodiscard]] bool empty() const noexcept { return *this == SetChannel{}; }
};

// MASTER: COMP, LIMIT and the fader.
struct SetMaster {
    SetCompressor comp;
    bool limit_on = true;
    bool limit_true_peak = true;
    std::array<float, limit_param_count> limit = default_limit_params(); // by LimitParam
    float level_db = 0.0f; // -inf to +6 (ADR 0372)

    bool operator==(const SetMaster&) const = default;
};

// ---- clips and scenes (issue #138) ------------------------------------------
//
// Ids are the stores' own and stay the same through a save and an open, so
// the scenes' slots keep pointing where they did. Undo
// history and what is playing are not in a set: opening one stops every
// track's clip and starts the undo history afresh.

// The most clips and scenes a set holds (more are dropped by
// clamp_set_state), and the highest id it takes.
inline constexpr std::size_t set_clips_max = 16384;
inline constexpr std::size_t set_scenes_max = 1024;
inline constexpr std::uint32_t set_id_max = 0x7fffffff;

// A clip: its contents as the store holds them (the notes with every field,
// the length in beats, the STEP view, its launch quantize, the rows added by
// hand, the name) and LINKED.
struct SetClip {
    ClipId id = no_clip;
    ClipContents contents;
    bool linked = false;

    bool operator==(const SetClip&) const = default;
};

// A scene: its contents (the slots: one clip id per track, no_clip empty).
struct SetScene {
    SceneId id = no_scene;
    SceneContents contents;

    bool operator==(const SetScene&) const = default;
};

// ---- the SONG CHAIN (issue #144, ADR 0170) -----------------------------------
//
// The steps by scene id (a step's own id is the store's, not the set's:
// opening a set numbers them afresh) and LOOP.
struct SetChainStep {
    SceneId scene = no_scene;
    std::uint32_t length = 0; // bars; 0: the scene's own (ChainStep::default_length)
    std::uint32_t repeat = 1; // 1..16

    bool operator==(const SetChainStep&) const = default;
};

struct SetChain {
    bool loop = false;
    std::vector<SetChainStep> steps; // in playing order, at most chain_steps_max

    bool operator==(const SetChain&) const = default;
};

// ---- the modulators (issue #139) --------------------------------------------
//
// The bank as the player set it (Engine::modulation(), the control thread's
// copy): each modulator's type, ON and settings (a MACRO's value is its
// MacroSetting::value), and the assignments in the table's order. What a
// modulator is doing as it runs (an LFO's phase, an envelope or a glide
// under way, a RANDOM's count of note-ons, its output) is not in a set: on
// restore a modulator whose settings change starts as a change from the
// controls does (a new type at its settings), one left alone runs on. A
// macro knob's PICKUP / JUMP belongs to the mapping file, not the set.

// How many of the 21 type settings (mod_type_setting_count) a type uses (MACRO 7, LFO 8, ENV 9, NOTE 6,
// RANDOM 5, STEP 4 + the 16 step values + FEEL, SCENE 2, none 0). A set holds the
// others at 0, their default. The GATE's (issue #298) come after the 21 and
// are every type's: always held.
[[nodiscard]] std::size_t set_modulator_setting_count(ModType type) noexcept;

struct SetModulators {
    std::array<ModulatorSettings, modulator_count> slots{};
    // In the table's order (the order they are summed in), at most
    // mod_assignment_capacity.
    std::vector<ModAssignment> assignments;
    // A SCENE modulator's per-scene values (issue #258, ADR 0303), the set
    // ones only, by scene id; empty for the other types. A set without them
    // has every scene unset.
    std::array<std::vector<ModSceneValue>, modulator_count> scene_values{};
    // Issue #359 (ADR 0381): the assignments on the master Level are from
    // before its range grew to +6 dB (old_master_level_spec): a set keeps
    // this until the last of them goes. False when there is none.
    bool old_master_range = false;

    bool operator==(const SetModulators&) const = default;
};

// ---- the TRACKS row (issue #140) --------------------------------------------
//
// Which engine tracks the TRACKS row shows, in its order, with their names
// and colours. The app holds it (ui::TrackList), not the engine: capture_set
// leaves it absent and restore_set ignores it; the app fills it before a
// save and applies it after an open. A set without it (absent) gets a row
// the app works out from the tracks that hold something.
inline constexpr std::size_t set_row_name_max = 64; // bytes; the app cuts names shorter

struct SetRowTrack {
    std::uint32_t track = 0; // the engine track (0-based; "track" from 1 in set.json)
    std::string name;        // empty: the default ("TRACK NN")
    std::uint32_t colour = 0; // the palette's index

    bool operator==(const SetRowTrack&) const = default;
};

struct SetRow {
    bool present = false;
    std::vector<SetRowTrack> tracks; // left to right

    bool operator==(const SetRow&) const = default;
};

// ---- MASTER's spectrum overlay (issue #226, ADR 0249, 0255) ------------------
//
// The tracks drawn over MAIN's spectrum on MASTER, in the order they were
// put on: engine tracks (0-based; from 1 in set.json), at most 4. The app
// holds it (ui::SpectrumOverlay), as the row: capture_set leaves it empty,
// restore_set ignores it. A set without it has none.
inline constexpr std::size_t set_spectrum_overlay_max = 4;

struct SetSpectrum {
    std::vector<std::uint32_t> overlay;

    bool operator==(const SetSpectrum&) const = default;
};

struct SetState {
    SetTransport transport;
    // Track 1 first. A track past the end is an empty track (SetTrack{}):
    // capture_set leaves trailing empty tracks out.
    std::vector<SetTrack> tracks;
    // Track 1's channel first (issue #137). As tracks: one past the end is
    // a default channel, and capture_set leaves trailing ones out.
    std::vector<SetChannel> channels;
    SetMaster master;
    // Every clip, by id ascending (issue #138).
    std::vector<SetClip> clips;
    // Every scene, in the order of the session grid.
    std::vector<SetScene> scenes;
    // The SONG CHAIN (issue #144).
    SetChain chain;
    // The 16 modulators and their assignments (issue #139).
    SetModulators modulators;
    // The TRACKS row (issue #140): the app's.
    SetRow row;
    // MASTER's spectrum overlay (issue #226): the app's.
    SetSpectrum spectrum;

    // Missing tracks and channels compare as default ones.
    friend bool operator==(const SetState& x, const SetState& y) noexcept
    {
        return x.transport == y.transport && same_list(x.tracks, y.tracks) && same_list(x.channels, y.channels) &&
               x.master == y.master && x.clips == y.clips && x.scenes == y.scenes &&
               x.chain == y.chain && x.modulators == y.modulators && x.row == y.row && x.spectrum == y.spectrum;
    }

private:
    template <typename T>
    static bool same_list(const std::vector<T>& x, const std::vector<T>& y) noexcept
    {
        const std::size_t n = x.size() > y.size() ? x.size() : y.size();
        static const T empty{};
        for (std::size_t i = 0; i < n; ++i) {
            if (!((i < x.size() ? x[i] : empty) == (i < y.size() ? y[i] : empty))) {
                return false;
            }
        }
        return true;
    }
};

// Pulls every value into its range (NaN becomes the default; a beat unit
// becomes the power of two at or below it). A sound without audio is
// empty (its other fields to their defaults); a root by hand needs a
// shaped sound.
// A channel: an FX or MIDI FX slot of an unknown type is emptied (the
// others keep their places); a parameter that isn't finite takes its
// type's default (the effects clamp the rest themselves, as from the
// setters); a dB level only NaN is refused (-inf stays).
// The transport's launch quantize: project, or a value it doesn't know, is
// bar.
// Clips and scenes: one without an id (0, or past set_id_max) or with the
// id of an earlier one is dropped, and clips are sorted by id. Each is
// normalised (clip.hpp, scene.hpp) and an empty name gets the store's
// (CLIP_001, SCENE_001). A slot naming a clip the set doesn't hold is
// emptied, and a scene holds at most set_tracks_max slots.
// The chain (issue #144): a step naming a scene the set doesn't hold is
// dropped; a repeat is clamped to 1..16, a length to 0..256 (0: the
// scene's); past 256 steps the rest are dropped.
// The modulators: a slot of a type this build doesn't know is emptied; a
// setting is clamped as the bank clamps it (NaN: the type's default), and
// the settings a type doesn't use are 0. An assignment is dropped when its
// modulator or target isn't one (mod_param_spec), its FROM or TO is NaN, its
// range is 0 / 0 once clamped (ADR 0188), it targets its own modulator's
// settings, or an earlier one has the same modulator, target and SEL flag;
// past 256 the rest are dropped. FROM and TO are clamped to -1..1, and a
// global target's track is 0. A SCENE modulator's scene values (issue
// #258): one without an id or NaN is dropped, a value is clamped to 0..1,
// the first of a scene is kept, they are sorted by id and kept to
// set_scenes_max; the other types hold none. clamp_set_state also drops
// those naming a scene the set doesn't hold.
// The row (issue #140): an entry past set_tracks_max or repeating an
// earlier track is dropped, and a name is cut to set_row_name_max bytes (at
// a UTF-8 character's start).
// The spectrum overlay (issue #226): a track past set_tracks_max or
// repeating an earlier one is dropped; past 4 the rest are dropped.
// (Allocates: not noexcept.)
void clamp_set_state(SetState& state);

// SPEECH in a set (issue #350), for a program that makes or changes one: the
// texts its SPEECH sounds may say with no render yet, each once (a sound's
// default, and the TEXT of every clip in its track's scene slots); and the
// speech for one, given to every sound that may say it. Returns how many took it.
[[nodiscard]] std::vector<SpeechRequest> missing_speech(const SetState& state);
std::size_t add_speech(SetState& state, const SpeechRequest& request, std::shared_ptr<const SpeechAudio> speech);
void clamp_set_track(SetTrack& track) noexcept;
void clamp_set_channel(SetChannel& channel) noexcept;
void clamp_set_modulators(SetModulators& modulators) noexcept;
// Issue #451 (ADR 0477): the transport and the master on their own, as
// clamp_set_state clamps them (Engine::restore_transport, restore_master).
void clamp_set_transport(SetTransport& transport) noexcept;
void clamp_set_master(SetMaster& master) noexcept;

// Issue #451 (ADR 0477): the parts of a set a change touched, as bits
// (Engine::take_set_changes). The app adds the two it holds (the TRACKS row
// and the spectrum overlay) above these.
inline constexpr std::uint32_t set_change_transport = 1u << 0;  // tempo, meter, launch quantize, ADD LAST length
inline constexpr std::uint32_t set_change_master = 1u << 1;     // COMP, LIMIT, level
inline constexpr std::uint32_t set_change_channels = 1u << 2;   // Level, Pan, MUTE, SOLO, VARI, COMP, TRACK FX, MIDI FX
inline constexpr std::uint32_t set_change_tracks = 1u << 3;     // a track's instrument (sounds, SHAPE, root by hand)
inline constexpr std::uint32_t set_change_modulators = 1u << 4; // the bank, the assignments, SCENE values
inline constexpr std::uint32_t set_change_clips = 1u << 5;
inline constexpr std::uint32_t set_change_scenes = 1u << 6;
inline constexpr std::uint32_t set_change_chain = 1u << 7;
inline constexpr std::uint32_t set_change_engine_parts = (1u << 8) - 1;

// The zone a track's set state publishes (SamplerZone: A's fields, b), and
// the set state of a zone as given (root by hand left out: it lives in the
// engine, not the zone).
[[nodiscard]] SamplerZone zone_of(const SetTrack& track);
[[nodiscard]] SetTrack set_track_of(const SamplerZone& zone);

} // namespace pun::engine
