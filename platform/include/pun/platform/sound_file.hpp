// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Loading sounds onto a track (issues #20, #21; ADR 0021, 0025, 0031, 0040,
// 0041): a take back from the library (recent_sounds.hpp) or a sound file
// (OPEN FILE..., or a file dropped onto the window).
//
// Files: WAV, AIFF and FLAC, decoded through JUCE; mono or stereo; any bit
// depth JUCE reads; 8 kHz to 384 kHz; up to max_file_minutes. The engine
// gets plain float buffers (engine::Sample) and stays JUCE-free. The format
// is found by the file's extension first, then by trying the others (a
// FLAC named .wav still loads); any other extension is refused as
// unsupported without being opened.
//
// Conversion: a sound at another rate than the engine's is converted at
// load time with the sinc resampler (engine::resample, ADR 0031), so voices
// read it at rate 1. The sound as read is kept (`original`): if the device
// rate changes later, reconvert_sound() converts it again from that, never
// from an already converted copy.
//
// A loaded file is not a take: it has no length in bars and is not added to
// the take library. Its shape is the whole file in SPEED mode at 1x (ADR
// 0149: it plays as is, and a trim changes the duration, never the pitch),
// and its snap follows the mode: 1/16 at the stored tempo (ADR 0112). The
// bars readout is derived from the song tempo at
// load time, stored with the shape as for any duration setting (ADR 0026):
// it is a readout only and does not change the sound. Its root is C3 (60)
// given until key detection lands; publishing it shapes it and runs key
// detection, as for a fresh take.
//
// Errors (a missing, unsupported, broken, truncated, empty or too long
// file) come back in `error`, with ok false; apply_to() then leaves the
// zone, and so the track, unchanged. Nothing here throws or crashes on a bad
// file. Truncation is caught two ways: a PCM file (WAV, AIFF) whose header
// promises more audio than the file holds, or any read during decoding that
// comes back short (PCM) or empty (FLAC) before the last frame.
//
// Threads: any thread but the audio thread (reads files, allocates). The app
// runs these on the RECENT SOUNDS worker thread, never on the message
// thread.

#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/engine/trim_snap.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace pun::platform {

enum class SoundOrigin : std::uint8_t {
    take, // a kept take from the library (RECENT SOUNDS)
    file, // a sound file (OPEN FILE..., drop)
};

// A sound read from disk, ready to be a zone's source.
struct LoadedSound {
    bool ok = false;
    std::string error;                  // e.g. "UNSUPPORTED FILE: a.mp3", "TRUNCATED FILE: a.wav", "AUDIO MISSING: ..."
    std::string name;                   // the take's entry name, or the file's name
    SoundOrigin origin = SoundOrigin::take;
    std::filesystem::path path;         // the file read
    std::filesystem::path metadata;     // takes: the sidecar (its root changes are written back; issue #25)
    std::string format;                 // "WAV", "AIFF", "FLAC"
    std::uint32_t bits = 0;             // the file's bit depth (32 for float)
    std::shared_ptr<const engine::Sample> sound;    // at the engine's rate
    std::shared_ptr<const engine::Sample> original; // as read, at the file's rate (== sound if not converted)
    double file_rate = 0.0;             // the file's rate
    bool resampled = false;             // file_rate != the engine's rate
    engine::SoundShape shape;           // SPEED 1x, the whole sound, at the take's / song tempo (ADR 0148, 0149)
    engine::TrimSnap snap = engine::TrimSnap::sixteenth; // with SHIFT: 1/16 for takes and files at SPEED 1x (ADR 0126, 0149)
    std::uint8_t root_note = 60;        // takes: the stored root; files: C3
    double root_cents = 0.0;
    std::string root_state;             // takes: as stored ("detected", "by hand", ...); files: empty
    [[nodiscard]] bool root_by_hand() const noexcept { return origin == SoundOrigin::take && root_state == "by hand"; }
    double milliseconds = 0.0;          // reading and converting

    // Makes it the zone's source (and, until shaping, its sound) with its
    // shape and root as the given root. Nothing if !ok: the zone stays.
    void apply_to(engine::SamplerZone& zone) const;
    // The same into one of the zone's sounds, A or B (issue #17): the other stays.
    void apply_to(engine::SamplerZone& zone, engine::SoundSlot sound) const;
};

// The longest file loaded, in minutes at its own rate (a 10 min stereo
// sound is 230 MB as floats at 48 kHz).
inline constexpr double max_file_minutes = 10.0;

// True for the extensions load_sound_file reads (.wav, .wave, .bwf, .aif,
// .aiff, .aifc, .flac; any case). For a drop: refuses other files at once.
[[nodiscard]] bool is_sound_file(const std::filesystem::path& path);

// Reads a sound file and converts it to engine_rate (0 or less: kept at
// the file's rate). tempo_bpm / beats_per_bar: the song tempo now, for the
// bars readout. Never throws.
[[nodiscard]] LoadedSound load_sound_file(const std::filesystem::path& path, double engine_rate,
                                          double tempo_bpm = 120.0, std::uint32_t beats_per_bar = 4);

// An imported instrument's sample (SFZ / Decent Sampler, issue #198, ADR
// 0223): as load_sound_file, plus Ogg Vorbis (.ogg, .oga; format "OGG",
// through JUCE's bundled libvorbis). An Ogg is refused only when it can't
// be opened or read (its decoder reads ahead, so a cut isn't caught).
[[nodiscard]] bool is_sample_file(const std::filesystem::path& path);
[[nodiscard]] LoadedSound load_sample_file(const std::filesystem::path& path, double engine_rate);

// The device rate changed: `loaded` converted again from its original to
// engine_rate, with `shape` (the zone's current one) carried over, its trim
// scaled to the new frame count. ok false (and an error) if `loaded` has no
// original. Never throws.
[[nodiscard]] LoadedSound reconvert_sound(const LoadedSound& loaded, const engine::SoundShape& shape,
                                          double engine_rate);

namespace detail {
// `sound` at `engine_rate` with the sinc resampler, or `sound` itself if
// the rates match or engine_rate <= 0. Allocates; may throw bad_alloc.
[[nodiscard]] std::shared_ptr<const engine::Sample> convert_to_rate(std::shared_ptr<const engine::Sample> sound,
                                                                    double engine_rate);
} // namespace detail

} // namespace pun::platform
