// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Opening a set from outside the app (issue #341, ADR 0371): the command
// line's set file and the one-instance rule, unit tested without the app.
//
// - `pun.ktu.red.3 <file.punk3>` (or .punset): the first argument that isn't
//   a flag (doesn't start with '-') names the set to open at start, made
//   absolute against the working directory. Any file: the set reader says
//   CAN'T OPEN when it isn't a set. One that doesn't exist is flagged (the
//   app says so on the red line and starts as without it).
// - The command line as one string (JUCE gives the app its parameters, and
//   a second instance's, that way): whitespace separates, double quotes
//   group and are removed (anywhere in an argument, as on Windows:
//   --settings="C:\a b\x.xml"), backslashes are kept (Windows paths).
// - One instance: a normal start takes part; a second one passes its set
//   file (or nothing: "come to the front") to the running app and quits.
//   An independent run takes no part, neither passing nor receiving: a test
//   or automation run, so it never talks to the player's running app. A run
//   is independent when it has --settings (its own settings folder, so its
//   own recent sets and recovery), or ends, captures or measures itself:
//   --quit-after, --snapshot, --snapshot-gl, --gallery-snapshot,
//   --capture-frames, --measure-frames.
// - --instance-id=<id> (tests): the run takes part even when independent,
//   in its own group: "pun.ktu.red.3-<id>" instead of "pun.ktu.red.3", so
//   two test runs can check the hand-over without the player's app.

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

inline constexpr std::string_view instance_group = "pun.ktu.red.3";

// Flags that make a run independent of the running app (see above).
inline constexpr std::string_view independent_flags[] = {
    "--settings",        "--quit-after",    "--snapshot",       "--snapshot-gl",
    "--gallery-snapshot", "--capture-frames", "--measure-frames",
};

// Splits a command line into its arguments (UTF-8): whitespace separates,
// double quotes group and are removed; an empty pair ("") is an empty
// argument.
[[nodiscard]] std::vector<std::string> split_command_line(std::string_view line);

struct Launch {
    std::filesystem::path set_file; // absolute; empty: none named
    bool set_file_missing = false;  // named, but not an existing file
    bool independent = false;       // a test or automation run (see above)
    std::string instance_id;        // --instance-id=<id>

    // Takes part in the one-instance rule: not independent, or given an id.
    [[nodiscard]] bool single_instance() const noexcept { return !independent || !instance_id.empty(); }
    // The group's name: the lock's and the messages' ("pun.ktu.red.3" or
    // "pun.ktu.red.3-<id>").
    [[nodiscard]] std::string group() const;
};

// Whether `path` is an existing file (null: std::filesystem's check).
using FileExists = std::function<bool(const std::filesystem::path&)>;

// The arguments (UTF-8, without the program's name). `cwd`: what a relative
// path is relative to.
[[nodiscard]] Launch parse_launch(const std::vector<std::string>& args, const std::filesystem::path& cwd,
                                  const FileExists& exists = {});
[[nodiscard]] Launch parse_launch(std::string_view command_line, const std::filesystem::path& cwd,
                                  const FileExists& exists = {});

// What a second instance passes to the running app: the set file quoted
// (it may hold spaces), or empty (just come to the front). Parsed back by
// parse_launch.
[[nodiscard]] std::string hand_over_line(const Launch& launch);

} // namespace pun::ui
