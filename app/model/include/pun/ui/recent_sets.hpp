// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// OPEN RECENT (issue #141, ADR 0166): the set menu's list of the last sets
// opened or saved, unit tested without a window. The app's SetSession
// keeps one, loads it from and writes it to recent-sets.txt next to the
// device settings (%APPDATA%\pun.ktu.red.3\), and the top bar shows it as
// the OPEN RECENT submenu.
//
// - At most recent_sets_max paths, newest first, no duplicates: two paths
//   are the same set when they match once normalised, ignoring case.
// - Each entry's label is the set's name (as under the logo); names that
//   clash get their folder too.
// - A missing file is flagged (greyed in the menu); the check is passed in.
// - The settings form: a header line, then one UTF-8 path per line. A
//   file that doesn't start with the header is an empty list.
//
// Message thread only.

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace pun::ui {

inline constexpr std::size_t recent_sets_max = 8;
inline constexpr std::string_view recent_sets_header = "pun.ktu.red.3 recent sets 1";

// The same set: equal once normalised (lexically, with the preferred
// separator), ignoring case on Windows and macOS (not on Linux).
[[nodiscard]] bool same_set_path(const std::filesystem::path& a, const std::filesystem::path& b);

class RecentSets {
public:
    // Opened or saved: `path` goes to the top (moved there when it is in the
    // list already), and the oldest past recent_sets_max goes. An empty path
    // is ignored. True when the list changed.
    bool push(const std::filesystem::path& path);
    // CLEAR LIST. True when the list changed.
    bool clear() noexcept;
    [[nodiscard]] const std::vector<std::filesystem::path>& paths() const noexcept { return paths_; }
    [[nodiscard]] bool empty() const noexcept { return paths_.empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return paths_.size(); }

private:
    std::vector<std::filesystem::path> paths_; // newest first
};

using SetExists = std::function<bool(const std::filesystem::path&)>;

struct RecentSetItem {
    std::filesystem::path path;
    std::string label;    // NAME, or NAME  (FOLDER) when names clash
    bool missing = false; // greyed
};

struct RecentSetMenu {
    std::vector<RecentSetItem> items; // newest first
    bool clear_enabled = false;       // CLEAR LIST: greyed when the list is empty
};

// The submenu as it shows now. `exists` checks each file (null: all exist).
[[nodiscard]] RecentSetMenu recent_set_menu(const RecentSets& recent, const SetExists& exists);

// The settings form, and back. A text that isn't one (no header) gives an
// empty list; blank lines are skipped, duplicates dropped, at most
// recent_sets_max kept.
[[nodiscard]] std::string recent_sets_text(const RecentSets& recent);
[[nodiscard]] RecentSets parse_recent_sets(std::string_view text);

} // namespace pun::ui
