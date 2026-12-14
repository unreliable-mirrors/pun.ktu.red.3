// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The .punk3 icon in Explorer (issue #363, ADR 0371). The Windows installer
// registers the file type, but Windows Installer doesn't tell Explorer that
// file types changed, so open windows would keep the old icon. The installed
// app tells it, once after each install or upgrade, at its first start. Run
// from anywhere else (the zip, a build) it never does. It only reads the
// registry. After an uninstall nobody tells: Explorer shows the old icon until
// it next looks.

#if !defined(_WIN32)
#error "file_types.hpp is for Windows"
#endif

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>

namespace pun::platform {

// What the installer left in HKCU\Software\unreliable-mirrors\pun.ktu.red.3.
struct Install {
    std::filesystem::path folder; // where it put the app
    std::uint64_t written = 0;    // when the key was last written: each install and upgrade writes it anew
};
[[nodiscard]] std::optional<Install> find_install();

// SHChangeNotify(SHCNE_ASSOCCHANGED): Explorer reads the types and icons again.
void send_file_types_changed();

enum class FileTypes {
    not_installed, // this exe isn't the installed app: nothing to tell
    known,         // told after this install already
    told,          // told now
};
// `note`: the file that remembers the install last told of.
[[nodiscard]] FileTypes tell_file_types(const std::optional<Install>& install, const std::filesystem::path& exe,
                                        const std::filesystem::path& note,
                                        const std::function<void()>& send = send_file_types_changed);

} // namespace pun::platform
