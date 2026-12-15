// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Where the app keeps its files (issue #274, ADR 0320): one helper for every
// folder, so each platform's layout is decided in one place.
//
// Desktop (Windows, Linux, macOS), as before:
//   Documents/pun.ktu.red.3/{sets,sounds,packs,voices,exports}   the player's files
//   <app data>/pun.ktu.red.3/                              settings (audio-device.xml,
//                                                          input-mapping.json, recent-sets.txt,
//                                                          recovery/)
//   <app data>/pun.ktu.red.3/{recent-sounds,recent-clips,imports}
// Android: everything in the app's own storage (Context.getFilesDir(), no
// permission needed; nothing else can read it, and it goes with the app):
//   <files>/{sets,sounds,packs,exports,recent-sounds,recent-clips,imports}
//   <files>/ the settings
// Files from elsewhere come in through Android's picker, copied into
// `imports` (or `sets`), and go out through it (document_copy.hpp).
//
// The layout is a pure function of the platform and its roots, so tests can
// check either platform's on any machine.

#include <filesystem>

namespace pun::platform {

enum class AppFolder {
    settings,      // the settings files' folder
    sets,          // OPEN / SAVE AS start here
    sounds,        // SAVE SOUND (issue #186)
    packs,         // installed instrument packs (issue #245)
    exports,       // EXPORT without a set
    recent_sounds, // the takes (issue #81)
    recent_clips,  // KEEP's clips (issue #38)
    imports,       // copies of picked files (Android)
    voices,        // installed NEURAL voices (issue #348, ADR 0412): Piper .onnx + .onnx.json
};

enum class FolderLayout { desktop, android };

// The platform's base folders: the user's documents and the app's data.
struct FolderRoots {
    std::filesystem::path documents;
    std::filesystem::path app_data;
};

[[nodiscard]] std::filesystem::path app_folder(AppFolder which, FolderLayout layout, const FolderRoots& roots);

// This build's layout and roots (JUCE's special locations; on Android the
// app's files directory).
[[nodiscard]] FolderLayout this_folder_layout() noexcept;
[[nodiscard]] FolderRoots this_folder_roots();

// The folder on this platform.
[[nodiscard]] std::filesystem::path app_folder(AppFolder which);

} // namespace pun::platform
