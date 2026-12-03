// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The system file chooser for every flow that picks a file or a folder
// (issue #274, ADR 0320): OPEN and SAVE AS (sets), IMPORT..., INSTALL
// PACK..., a sound file for a track or a keymap zone, a GIF, EXPORT's folder.
//
// Desktop: juce::FileChooser's native dialog, files as they are.
// Android: the same chooser is the Storage Access Framework, which hands back
// content:// documents. A picked file is copied into the app's storage
// (platform::copy_in) and the flow goes on with the copy; a picked folder
// (IMPORT...) is copied in with the files the flow wants; SAVE AS writes the
// set in the app's sets folder and copies it out to the document the player
// created; EXPORT copies its files out to the folder the player picked.
//
// Asynchronous: the message thread never waits on the dialog. The caller
// keeps the chooser (one at a time on Android) in `holder`. Message thread.

#include <pun/platform/document_copy.hpp>

#include <juce_gui_basics/juce_gui_basics.h>

#include <filesystem>
#include <functional>
#include <memory>

namespace pun::app::file_picker {

// True where the chooser gives documents, not files (Android).
[[nodiscard]] bool picks_documents() noexcept;

// A file to read. `done(file, error)`: the local file (the picked one, or its
// copy in `copy_into`), or juce::File() when cancelled (error empty) or the
// copy failed (error: the reason, in capitals).
using OpenDone = std::function<void(const juce::File& file, const juce::String& error)>;
void open_file(std::unique_ptr<juce::FileChooser>& holder, const juce::String& title, const juce::File& start,
               const juce::String& patterns, const std::filesystem::path& copy_into, OpenDone done);

// A folder to read (Android's IMPORT...): its files for which `keep` is true
// copied into `copy_into`/<its name>; `done` gets that folder.
void open_folder(std::unique_ptr<juce::FileChooser>& holder, const juce::String& title,
                 const std::filesystem::path& copy_into, std::function<bool(std::string_view)> keep, OpenDone done);

// Where SAVE AS writes. Desktop: `local` is the chosen file, `document`
// null. Android: `document` is the created document and `local` a file of its
// name in `local_folder`: write `local`, then copy it out (copy_out). Both
// empty when cancelled.
struct SaveTarget {
    juce::File local;
    std::shared_ptr<platform::Document> document;
};
void save_file(std::unique_ptr<juce::FileChooser>& holder, const juce::String& title, const juce::File& suggested,
               const juce::String& patterns, const std::filesystem::path& local_folder,
               std::function<void(const SaveTarget&)> done);

// A folder to write into (EXPORT): desktop, the folder (`folder`; `document`
// null); Android, the picked folder as a document to copy into, and its name.
// All empty when cancelled.
struct FolderTarget {
    juce::File folder;
    std::shared_ptr<platform::Document> document;
    juce::String name;
};
void choose_folder(std::unique_ptr<juce::FileChooser>& holder, const juce::String& title, const juce::File& start,
                   std::function<void(const FolderTarget&)> done);

} // namespace pun::app::file_picker
