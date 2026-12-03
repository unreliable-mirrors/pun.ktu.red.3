// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The startup timings' clock (issue #11; Android, issue #274): milliseconds
// since this process was created.
//   Windows: the process's creation time (GetProcessTimes).
//   Linux and Android: the process's start in /proc/self/stat (clock ticks
//     since boot, 10 ms) against CLOCK_BOOTTIME, read once and then carried
//     on by the steady clock. On Android the process is forked from the
//     zygote when the app is launched, well before our library is loaded, so
//     this counts what the launch costs before our code runs.
//   macOS (and if /proc can't be read): since static initialisation, a few
//     ms after the process starts.

#include <cstdint>
#include <optional>
#include <string_view>

namespace pun::platform {

[[nodiscard]] double ms_since_process_start();

// /proc/<pid>/stat's starttime (field 22, clock ticks since boot). The
// command name (field 2) is in parentheses and may hold spaces and ')': the
// fields are counted after its last ')'.
[[nodiscard]] std::optional<std::uint64_t> proc_stat_start_ticks(std::string_view stat);

} // namespace pun::platform
