// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Files through Android's picker (issue #274, ADR 0320). Android's file
// chooser (the Storage Access Framework, through juce::FileChooser) hands
// back content:// URLs, not paths: a document to read or write through a
// stream, a name to show, and for a folder ("tree") its children. The app's
// code works on paths, so:
//   - a picked file is copied in (copy_in) to the app's storage
//     (app_folders.hpp's `imports`, or `sets`) and opened from there;
//   - a picked folder (IMPORT... of an SFZ / Decent Sampler instrument,
//     whose samples sit beside it) is copied in with copy_tree_in;
//   - a file written for SAVE AS or EXPORT is written locally first, then
//     copied out (copy_out, copy_files_out) to the picked document or folder.
// Document is the picked thing: a local file or folder (the desktop, where
// the chooser gives files, and tests), or an Android document
// (juce::AndroidDocument). Tests can also give their own.
//
// Message thread or any one thread at a time; the copies block (files of a
// few MB: fine on the message thread).

#include <juce_core/juce_core.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace pun::platform {

class Document {
public:
    virtual ~Document() = default;
    // The name to show and to copy to (UTF-8): "Grand Piano.sfz".
    [[nodiscard]] virtual std::string name() const = 0;
    [[nodiscard]] virtual bool is_folder() const = 0;
    // A folder's children (none for a file).
    [[nodiscard]] virtual std::vector<std::unique_ptr<Document>> children() const = 0;
    // A file's bytes; null if it can't be read.
    [[nodiscard]] virtual std::unique_ptr<juce::InputStream> read() const = 0;
    // A file's new contents (the old ones are replaced); null if it can't
    // be written.
    [[nodiscard]] virtual std::unique_ptr<juce::OutputStream> write() const = 0;
    // A folder's new child file or folder; null if it can't be made. A name
    // already taken may get another (as Android's providers do: "a (1).wav").
    [[nodiscard]] virtual std::unique_ptr<Document> create_file(const std::string& name) const = 0;
    [[nodiscard]] virtual std::unique_ptr<Document> create_folder(const std::string& name) const = 0;
};

// A local file or folder as a Document.
[[nodiscard]] std::unique_ptr<Document> local_document(const juce::File& file);

// What the chooser picked: a file:// URL is a local document; anything else
// (Android's content:// URLs) an Android document, `tree` for a picked
// folder. Null when it isn't one (an empty URL; off Android, a non-file URL).
[[nodiscard]] std::unique_ptr<Document> picked_document(const juce::URL& url, bool tree = false);

// The MIME type Android's providers get for a new file named so (their
// extension is kept): audio types for audio files, else
// application/octet-stream.
[[nodiscard]] std::string mime_type_for(std::string_view file_name);

// A name to keep a copy under: the last path part of `name`, without
// characters a file name can't have (on any of our platforms), at most 120
// bytes; "picked" when nothing is left.
[[nodiscard]] std::string copy_name(std::string_view name);

struct CopyResult {
    bool ok = false;
    std::string reason;                 // not ok: in capitals, for CAN'T OPEN: <reason>
    std::filesystem::path path;         // copy_in: the local copy; copy_tree_in: its folder
    std::vector<std::filesystem::path> files; // copy_tree_in: the files copied (sorted)
    std::uint64_t bytes = 0;
    explicit operator bool() const noexcept { return ok; }
};

namespace copy_reason {
inline constexpr std::string_view cant_read = "CAN'T READ THE PICKED FILE";
inline constexpr std::string_view cant_write = "CAN'T WRITE THE COPY";
inline constexpr std::string_view cant_write_out = "CAN'T WRITE TO THE PICKED PLACE";
inline constexpr std::string_view not_a_folder = "NOT A FOLDER";
inline constexpr std::string_view nothing_to_copy = "NOTHING TO COPY";
} // namespace copy_reason

// Copies a picked file into `folder` (made if missing) under copy_name of
// its name. A file of that name already there with the same bytes is reused
// (opening the same file twice keeps one copy); a different one stays, and
// the copy gets the next free "<stem> (2)<ext>".
[[nodiscard]] CopyResult copy_in(const Document& file, const std::filesystem::path& folder);

// Copies a picked folder into `folder`/<its copy_name>, the files for which
// `keep(name)` is true, with their subfolders (at most 8 deep), replacing
// files of the same names from an earlier copy.
[[nodiscard]] CopyResult copy_tree_in(const Document& tree, const std::filesystem::path& folder,
                                      const std::function<bool(std::string_view name)>& keep);

// Writes the local file `from` to the picked document `to` (SAVE AS).
[[nodiscard]] CopyResult copy_out(const std::filesystem::path& from, const Document& to);

// Copies local files into the picked folder `to` (EXPORT): each file's path
// under `base` is kept (subfolders made in `to`; an existing one is reused).
[[nodiscard]] CopyResult copy_files_out(const std::vector<std::filesystem::path>& files,
                                        const std::filesystem::path& base, const Document& to);

} // namespace pun::platform
