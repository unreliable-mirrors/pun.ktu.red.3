// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// KEEP and RECENT CLIPS (issue #38, ADR 0043, 0056, 0073): a library of
// clips across projects, in the app's data folder
// (%APPDATA%/pun.ktu.red.3/recent-clips/ in the app; any folder in tests).
//
// KEEP writes a clip's contents (engine::ClipContents: name, beats, step,
// launch quantize, added rows, notes) as one small JSON file:
//
//   clip-20261123-142501-123.json    the UTC time it was kept, to the ms;
//                                    "-2", "-3"... if that name is taken
//
//   { "format": "pun.ktu.red.3 clip", "version": 2,
//     "kept_at": "2026-11-23T14:25:01.123Z", "kept_at_unix_ms": ...,
//     "hash": "<16 hex digits>",          FNV-1a 64 of the contents
//     "name": "CLIP_001", "beats": 8, "step": "1/16", "quantize": "project",
//     "rows": [62, 48],
//     "notes": [[pitch, start, length, velocity, accent], ...] }
//
// "beats" is the length (ADR 0323). A version 1 file (before 3/4) has
// "bars" instead, each a 4/4 bar: it reads as 4 beats a bar. KEEP writes
// version 2.
//
// Start and length are in clip ticks (960 per beat, clip.hpp); accent is 0
// or 1. A file is written to `<name>.part` and renamed: no partial file.
//
// KEEP twice: a clip whose contents equal a kept clip's (the hash, then the
// contents compared) is not written again: that file is rewritten with the
// new "kept_at" (it moves to the top). Any change (a note, the name, the
// length...) makes a new file.
//
// RECENT CLIPS, as RECENT SOUNDS (ADR 0040): every kept clip, newest first,
// no cap. The index, recent-clips-index.json in the folder, holds each
// file's name, its last write time, and the row (name, beats, note count,
// when, hash). It is a cache; the clip files stay the truth:
//   - opening reads the index and lists the folder (names and write times,
//     no file opened): a file the index lacks or one written since is read,
//     an entry whose file is gone is dropped, and the index is rewritten if
//     anything changed;
//   - a missing or broken index (not JSON, another format or version, a bad
//     entry) is rebuilt from all the files;
//   - a broken clip file is skipped and counted.
//
// Loading an entry reads its file back as ClipContents (load_kept_clip, or
// load() on the worker). add_kept_clip() makes it a new clip in the engine's
// store: a new id, so a fresh undo history (ADR 0072); launching it is the
// caller's.
//
// Threads: open / keep / load only queue the work; it runs on the library's
// own thread (or in process(), with the thread off, for tests), never on
// the audio thread. entries(), revision(), last_open() and last_keep() may
// be called from any thread but the audio thread; the UI polls revision(),
// an atomic. Nothing here throws.

#include <pun/engine/clip.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace pun::engine {
class Engine;
}

namespace pun::platform {

// One row of RECENT CLIPS.
struct RecentClip {
    std::string name;                  // the clip's name, e.g. "CLIP_001"
    std::filesystem::path file;        // its JSON file
    std::int64_t file_time = 0;        // the file's last write time when it was read (file clock ticks)
    std::uint32_t beats = 4;           // the length in beats (ADR 0323)
    std::uint32_t notes = 0;           // note count
    std::string kept_at;               // ISO 8601, UTC
    std::int64_t kept_at_unix_ms = 0;
    std::uint64_t hash = 0;            // of the contents (clip_contents_hash)
};

// The result of a KEEP.
struct ClipKeep {
    bool ok = false;
    bool refreshed = false;            // unchanged since an earlier keep: only its "kept_at" moved
    std::filesystem::path file;
    std::string name;                  // the clip's
    std::uint32_t notes = 0;
    std::string error;                 // why it failed

    // "KEPT CLIP_001 (12 NOTES)", "KEPT CLIP_001 AGAIN (UNCHANGED)", "NOT KEPT: ...".
    [[nodiscard]] std::string describe() const;
};

// A kept clip read back.
struct LoadedClip {
    bool ok = false;
    engine::ClipContents contents;     // normalised
    std::filesystem::path file;
    std::string error;                 // "CLIP MISSING: ...", "BROKEN CLIP: ..."
    double milliseconds = 0.0;
};

struct ClipLibrarySettings {
    std::filesystem::path folder;      // made when the first clip is kept
    bool background = true;            // a worker thread; off: process() does the work (tests)
    // The time a KEEP is stamped with. Default: the system clock. Tests set it.
    std::function<std::chrono::system_clock::time_point()> now;
};

// What the last open did.
struct RecentClipsOpen {
    bool done = false;
    bool index_found = false;
    bool rebuilt = false;              // missing or broken: rebuilt from the files
    std::string why;                   // "", "NO INDEX", "INDEX BROKEN: ..."
    std::size_t entries = 0;
    std::size_t files_read = 0;        // clip files parsed: new, changed, or all on a rebuild
    std::size_t files_skipped = 0;     // broken files, not listed
    bool index_written = false;
    std::string index_error;
    double milliseconds = 0.0;
};

// The file's JSON (kept_at as given) and back. clip_from_json gives nullopt
// unless it is a clip file of a version this build reads.
[[nodiscard]] std::string clip_json(const engine::ClipContents& contents, const std::string& kept_at,
                                    std::int64_t kept_at_unix_ms);
struct ClipFile {
    engine::ClipContents contents;     // normalised
    std::string kept_at;
    std::int64_t kept_at_unix_ms = 0;
    std::uint64_t hash = 0;
};
[[nodiscard]] std::optional<ClipFile> clip_from_json(const std::string& text);
// FNV-1a 64 of the contents' canonical JSON (normalised first).
[[nodiscard]] std::uint64_t clip_contents_hash(const engine::ClipContents& contents);

// Reads a kept clip's file. Any thread but the audio thread.
[[nodiscard]] LoadedClip load_kept_clip(const RecentClip& entry);

// Engine glue (control thread): the loaded clip as a new clip in the
// engine's store (a new id: no undo history). no_clip if not ok.
engine::ClipId add_kept_clip(engine::Engine& engine, const LoadedClip& loaded);

class ClipLibrary {
public:
    static constexpr const char* index_file_name = "recent-clips-index.json";

    // Queues the first open (the worker starts at once when background).
    explicit ClipLibrary(ClipLibrarySettings settings);
    // Does what is queued, then stops the thread.
    ~ClipLibrary();

    ClipLibrary(const ClipLibrary&) = delete;
    ClipLibrary& operator=(const ClipLibrary&) = delete;

    // %APPDATA%/pun.ktu.red.3/recent-clips on Windows.
    [[nodiscard]] static std::filesystem::path default_location();

    // Queue: read the index again and check it against the folder.
    void open();
    // Queue: KEEP these contents (a copy). `done` (may be empty) is called
    // on the worker thread with the result, which last_keep() also gives.
    using KeepDone = std::function<void(const ClipKeep&)>;
    void keep(engine::ClipContents contents, KeepDone done = {});
    // Queue: read an entry back; `done` is called on the worker thread.
    using LoadDone = std::function<void(const LoadedClip&)>;
    void load(const RecentClip& entry, LoadDone done);

    // With the background thread off: does all the queued work now.
    bool process();
    // Waits until nothing is queued or running; true if so.
    bool wait_until_idle(std::chrono::milliseconds timeout);

    // Newest first (kept_at, then file name).
    [[nodiscard]] std::vector<RecentClip> entries() const;
    [[nodiscard]] std::size_t size() const;
    // Bumped every time the entries change.
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_.load(std::memory_order_acquire); }
    [[nodiscard]] RecentClipsOpen last_open() const;
    [[nodiscard]] std::optional<ClipKeep> last_keep() const;
    [[nodiscard]] const std::filesystem::path& folder() const noexcept { return settings_.folder; }
    [[nodiscard]] std::filesystem::path index_path() const { return settings_.folder / index_file_name; }

private:
    using Job = std::function<void()>;
    void queue(Job job);
    void run();
    bool work_once(std::unique_lock<std::mutex>& lock);

    void do_open();
    ClipKeep do_keep(const engine::ClipContents& contents);
    std::string write_index(const std::vector<RecentClip>& entries) const; // empty, or why not
    void publish(std::vector<RecentClip> entries);                        // sorts, swaps in, bumps the revision

    ClipLibrarySettings settings_;

    mutable std::mutex mutex_;         // the job queue
    std::condition_variable wake_;
    std::condition_variable idle_;
    std::deque<Job> jobs_;
    bool busy_ = false;
    bool stopping_ = false;

    mutable std::mutex data_mutex_;    // entries_, last_open_, last_keep_
    std::vector<RecentClip> entries_;
    RecentClipsOpen last_open_;
    std::optional<ClipKeep> last_keep_;
    std::atomic<std::uint64_t> revision_{0};

    std::thread thread_;               // last: started after everything above
};

} // namespace pun::platform
