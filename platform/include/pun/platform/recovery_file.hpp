#pragma once

// The recovery files (issue #142, ADR 0166): autosave writes the set to
// `<base>\recovery\recovery.punset`, the base being the folder of the device
// settings (%APPDATA%\pun.ktu.red.3, or next to --settings=<file>), and
// `recovery.json` beside it:
//
//   { "format": 1, "path": "C:\\sets\\Gig.punset", "name": "GIG",
//     "written": 1764150000000 }
//
// "path" is the set's own file ("" for an untitled set), "name" the name
// under the logo, "written" when (ms since 1970, UTC).
//
// - write(): the set (SetFile::write: a .tmp renamed over the file), then,
//   only once that succeeded, recovery.json the same way. Run on the set
//   thread (SetIo::run), so it is ordered with saves, opens and remove().
// - remove(): both files (missing ones are fine).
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
    [[nodiscard]] static std::filesystem::path set_file(const std::filesystem::path& folder)
    {
        return folder / "recovery.punset";
    }
    [[nodiscard]] static std::filesystem::path info_file(const std::filesystem::path& folder)
    {
        return folder / "recovery.json";
    }

    static SetWriteResult write(const std::filesystem::path& folder, const engine::SetState& state, RecoveryInfo info);
    static SetWriteResult remove(const std::filesystem::path& folder);
    [[nodiscard]] static bool exists(const std::filesystem::path& folder);
    [[nodiscard]] static std::optional<RecoveryInfo> read_info(const std::filesystem::path& folder);

    // The info file's text, and an info from it (exposed for tests).
    [[nodiscard]] static std::string info_json(const RecoveryInfo& info);
    [[nodiscard]] static std::optional<RecoveryInfo> parse_info(const std::string& json);
};

} // namespace pun::platform
