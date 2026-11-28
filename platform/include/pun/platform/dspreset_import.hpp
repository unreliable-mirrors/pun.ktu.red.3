// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Decent Sampler import (issue #198, ADR 0223 "Import"; as built: ADR 0229
// or the next free number): a `.dspreset` (XML) becomes a KEYMAP sound.
//
// Read: <DecentSampler> -> <groups> -> <group> -> <sample>. An attribute
// not on a <sample> is taken from its <group>, then from <groups>:
//   path                     the sample, relative to the preset's folder
//                            (or absolute; '\' or '/'); WAV, AIFF, FLAC or
//                            Ogg Vorbis (load_sample_file)
//   rootNote, loNote, hiNote MIDI numbers or note names (C3 = 60, as the
//                            app); defaults 60, 0, 127
//   loVel, hiVel             1-127; defaults 1, 127
//   start, end               frames of the file; `end` is the last frame
//                            played (inclusive)
//   loopEnabled, loopStart,  frames, loopEnd inclusive; loopCrossfade in
//   loopEnd, loopCrossfade   frames (X-Fade in ms). Loop on without points:
//                            the WAV's own loop (its smpl chunk), else S..E
//   volume                   linear (0.5) or dB ("-3dB"); the three levels
//                            multiply (their dB add)
//   tuning                   semitones (fractions allowed); the levels add.
//                            Whole semitones move the root, the rest is the
//                            fine tune
//   pan                      -100..100
//   attack, decay, sustain,  the AMP envelope (seconds; sustain 0-1). One
//   release                  per sound: the first zone's, reported if the
//                            zones differ
//   seqMode, seqPosition,    round robin: zones with a seqPosition under a
//   seqLength                seqMode of round_robin (random and true_random
//                            play in turn, reported) share a group per the
//                            element that set the mode, ordered by
//                            seqPosition; a seqPosition past seqLength
//                            never plays in Decent Sampler and is dropped
//   trigger                  attack (or none) plays; first / legato play
//                            as attack (reported); release is dropped
//   enabled="false"          on a group: the group is skipped
// Skipped and reported: <effects>, <ui>, <modulators>, <midi>,
// <noteSequences>, <tags>, <buses> and any other element, and every other
// attribute (by name, with a count). A sample that can't be read is
// reported once and its zones left out; past 256 zones the rest are
// dropped and counted.
//
// Never throws or crashes: bad XML, a wrong root element, bad numbers and
// files that aren't presets come back as an error or a report line.
// Threads: any but the audio thread (reads files, allocates).

#include <pun/platform/import_result.hpp>

#include <filesystem>

namespace pun::platform {

// Reads `path` and its samples, converted to engine_rate (0 or less: each
// at its file's rate).
[[nodiscard]] ImportResult import_dspreset(const std::filesystem::path& path, double engine_rate = 0.0);

// True for a .dspreset (any case): for a drop onto a track.
[[nodiscard]] bool is_dspreset_file(const std::filesystem::path& path);

} // namespace pun::platform
