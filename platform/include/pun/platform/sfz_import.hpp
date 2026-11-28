// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SFZ import (issue #197, ADR 0223): an .sfz instrument read into a keymap
// sound's zones (engine/keymap.hpp), its samples decoded, plus one AMP
// envelope for the sound and a report of what couldn't be mapped.
//
// Text (parse_sfz):
// - headers <control>, <global>, <master>, <group>, <region>, inheriting
//   in that order (a <global> clears the <master> and <group> below it, a
//   <master> the <group>); <control> gives default_path, note_offset and
//   octave_offset. Other headers (<curve>, <effect>, <midi>, <sample>, ...)
//   are skipped with their opcodes, and reported;
// - `name=value`; a value runs to the next ` name=`, header or line end,
//   so sample paths may hold spaces; comments `//` (at a line start or
//   after a space) and `/* */`;
// - `#define $NAME value` (then `$NAME` is replaced in the lines after it)
//   and `#include "file"` (relative to the .sfz's folder, as the format
//   says; 8 deep at most, a cycle or a missing file reported).
//
// Opcodes (import_sfz), everything else is skipped and counted:
// - sample (relative to the .sfz's folder, after default_path; / or \),
//   lokey / hikey / key (key also sets the centre), lovel / hivel,
//   pitch_keycenter (a number or a note name; `sample`: the WAV's own unity
//   note), tune (cents), transpose (semitones), offset / end (end is the
//   last frame, inclusive; end = 0 or -1 is a silent region, dropped),
//   loop_mode (no_loop / one_shot: off; loop_continuous / loop_sustain: on;
//   unset: on when the WAV holds a loop, at its points), loop_start /
//   loop_end (also loopstart / loopend; inclusive), loop_crossfade
//   (seconds; unset: a hard seam, as SFZ plays), volume (dB), amplitude
//   (%), pan (-100..100), ampeg_attack / decay / sustain (%) / release
//   (seconds), seq_length / seq_position (round robin), trigger (attack
//   plays; release, first, legato, release_key drop the region).
// - Notes: names c4, c#4, db4, c-1 (SFZ's octaves: c4 = 60, middle C) or
//   numbers. The project names 60 C3 (Ableton's naming); only the MIDI
//   numbers matter here, so an SFZ c4 lands on the project's C3 (60).
// - Pitch: tune and transpose fold into the zone's root and fine tune: the
//   region sounds (transpose x 100 + tune) cents higher, so its root is the
//   centre minus the whole semitones and the rest (within +-50) is the fine
//   tune.
// - Round robin: the regions of one <group> (or of the <master> / <global>
//   they sit in when not in a group) with seq_length > 1 share a keymap
//   group; within it the zones are ordered by seq_position (the engine
//   plays a group's zones in zone order).
// - The AMP envelope is one per sound: each stage takes the value the kept
//   regions share, or, when they differ, the most common (ties: the first
//   region's), and the report says so. Unset stages are SFZ's defaults
//   (attack 0, decay 0, sustain 100 %, release 1 ms). No ampeg_ ADSR
//   opcode anywhere: no envelope (the track's stays).
//
// Samples: WAV, AIFF, FLAC and Ogg Vorbis (load_sample_file), mono or stereo,
// each file decoded once however many regions use it, converted to the
// engine's rate (offsets and loop points scaled to the converted frames).
// A missing, unreadable or unsupported sample is reported and its regions
// dropped. At most Keymap::max_zones zones; the rest are dropped and
// reported.
//
// Nothing here throws or crashes on a bad file: broken syntax is skipped
// and reported, and import_sfz catches what's left. Threads: any thread
// but the audio thread (reads files, allocates).

#include <pun/platform/import_result.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pun::platform {

// What the import couldn't map, for the list shown after it (ADR 0223).
struct SfzReport {
    // Opcodes not supported, each with how many times it was seen
    // (sorted by name), e.g. {"lorand", 12}.
    std::vector<std::pair<std::string, int>> skipped_opcodes;
    // Headers skipped with their opcodes, with counts, e.g. {"effect", 1}.
    std::vector<std::pair<std::string, int>> skipped_headers;
    // Sample files not found (as written in the .sfz, each once).
    std::vector<std::string> missing_samples;
    // Regions not made into zones, each with why, e.g.
    // "region 4 (line 12): trigger=release".
    std::vector<std::string> dropped_regions;
    // Everything else: syntax skipped, bad values, approximations
    // (loop_sustain played as a loop, the envelope's regions differing),
    // #include problems. At most max_notes, then one line of how many more.
    std::vector<std::string> notes;
    static constexpr std::size_t max_notes = 200;

    // One line each, for ImportResult::report: "SKIPPED OPCODE: lorand (12)",
    // "SKIPPED HEADER: <effect> (1)", "SAMPLE MISSING: a.wav", "DROPPED region 4 (line 12):
    // trigger=release", then the notes.
    [[nodiscard]] std::vector<std::string> lines() const;

    [[nodiscard]] bool empty() const noexcept
    {
        return skipped_opcodes.empty() && skipped_headers.empty() && missing_samples.empty() &&
               dropped_regions.empty() && notes.empty();
    }
};

// One region with every opcode it inherits, as text (parse_sfz's output).
// Unsupported opcodes are counted in the report by parse_sfz (once per
// time written, not per region inheriting them) and left out here.
struct SfzRegion {
    // In order: <control>'s, <global>'s, <master>'s, <group>'s, the
    // region's own; a later one of the same name wins.
    std::vector<std::pair<std::string, std::string>> opcodes;
    std::string where;       // e.g. "line 12", "keys.sfz line 3" (an #include)
    std::uint32_t scope = 0; // the <group> (or <master> / <global>) it sits in: its round-robin set

    // The last value given for `name`, or nullptr.
    [[nodiscard]] const std::string* find(std::string_view name) const noexcept;
};

// Parses SFZ text. `folder` is where #include files are looked for (the
// .sfz's own); empty: #include is reported and skipped. Never throws but
// bad_alloc.
[[nodiscard]] std::vector<SfzRegion> parse_sfz(std::string_view text, const std::filesystem::path& folder,
                                               SfzReport& report);

// True for a .sfz file name (any case): a drop is offered as an import.
[[nodiscard]] bool is_sfz_file(const std::filesystem::path& path);

// A MIDI note from an SFZ value: a number (0-127) or a name (c4 = 60,
// c#4 / db4 = 61, c-1 = 0; any case). -1 if it is neither or out of range.
[[nodiscard]] int sfz_note(std::string_view value) noexcept;

// Reads an .sfz and its samples into the shared ImportResult (as the
// Decent Sampler import does): the zones, the AMP envelope when some region
// sets an ampeg_ ADSR opcode (none: the track's stays), and the report as
// lines: SfzReport::lines(). engine_rate <= 0 keeps each sample at its own
// rate. Never throws.
[[nodiscard]] ImportResult import_sfz(const std::filesystem::path& path, double engine_rate = 0.0);

} // namespace pun::platform