// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The recovery files (issue #142, ADR 0166): autosave writes the set to
// `<base>\recovery\recovery.punk3` (ADR 0189), the base being the folder of
// the device settings (%APPDATA%\pun.ktu.red.3, or next to
// --settings=<file>), and `recovery.json` beside it:
//
//   { "format": 1, "path": "C:\\sets\\Gig.punk3", "name": "GIG",
//     "written": 1764150000000 }
//
// "path" is the set's own file ("" for an untitled set), "name" the name
// under the logo, "written" when (ms since 1970, UTC).
//
// - write(): the set (SetFile::write: a .tmp renamed over the file), then,
//   only once that succeeded, recovery.json the same way. Run on the set
//   thread (SetIo::run), so it is ordered with saves, opens and remove().
//   An older recovery.punset (before ADR 0189) is removed once it has
//   been replaced.
// - remove(): every file, recovery.punset too (missing ones are fine).
// - exists(): recovery.punk3 or an older recovery.punset is there; it is
//   offered (found_set_file()) and deleted by the same rules.
// - read_info(): recovery.json; none when missing or broken.

#include <pun/platform/set_file.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace pun::platform {

struct RecoveryInfo {
    std::filesystem::path set_path; // empty: untitled
    std::string name;               // UTF-8, as under the logo
    std::int64_t written_ms = 0;    // ms since 1970 (UTC); 0: write() fills it in
};

struct RecoveryFiles {
    static constexpr const char* folder_name = "recovery";

    // `<base>\recovery`.
    [[nodiscard]] static std::filesystem::path folder(const std::filesystem::path& base) { return base / folder_name; }
    // The set file write() makes (ADR 0189), and the one written before 0189.
    [[nodiscard]] static std::filesystem::path set_file(const std::filesystem::path& folder)
    {
        return folder / "recovery.punk3";
    }
    [[nodiscard]] static std::filesystem::path old_set_file(const std::filesystem::path& folder)
    {
        return folder / "recovery.punset";
    }
    // The set file to offer: set_file() when it is there, else an older
    // old_set_file() when that is, else set_file().
    [[nodiscard]] static std::filesystem::path found_set_file(const std::filesystem::path& folder);
    [[nodiscard]] static std::filesystem::path info_file(const std::filesystem::path& folder)
    {
        return folder / "recovery.json";
    }

    // With `cache` (autosave's, issue #200), samples unchanged since the last
    // write are copied from the previous recovery file (SetFile::write).
    static SetWriteResult write(const std::filesystem::path& folder, const engine::SetState& state, RecoveryInfo info,
                                SetWriteCache* cache = nullptr);
    static SetWriteResult remove(const std::filesystem::path& folder);
    [[nodiscard]] static bool exists(const std::filesystem::path& folder);
    [[nodiscard]] static std::optional<RecoveryInfo> read_info(const std::filesystem::path& folder);

    // The info file's text, and an info from it (exposed for tests).
    [[nodiscard]] static std::string info_json(const RecoveryInfo& info);
    [[nodiscard]] static std::optional<RecoveryInfo> parse_info(const std::string& json);
};

} // namespace pun::platform
