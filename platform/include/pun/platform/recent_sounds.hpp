// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// RECENT SOUNDS (issue #20, ADR 0021, 0039, 0040): every take kept in the
// take library (take_library.hpp), from every session, newest first, with
// its name, length in bars, root key and when it was kept. No cap.
//
// The index: one file in the library folder, recent-sounds-index.json,
// holding each take's sidecar fields plus the sidecar's name and its last
// write time. It is a cache of the sidecars, which stay the truth:
//   - opening reads the index and lists the folder (names and write times
//     only, no file is opened). A sidecar the index lacks, or one written
//     since (a root rewrite), is read; an entry whose sidecar is gone is
//     dropped. The index is rewritten if anything changed;
//   - a missing or broken index (not JSON, another format or version, a bad
//     entry) is rebuilt from all the sidecars;
//   - a broken sidecar is skipped (and counted); a sidecar whose WAV is
//     missing is listed, flagged audio_missing, and refuses to load.
// While the app runs the list is kept current by the take library's
// listener (take_written: one sidecar read and an index rewrite per write),
// never by polling the disk. The UI polls revision(), an atomic.
//
// Loading an entry (load_recent_sound, or load() on the worker thread):
// reads its WAV (our float-32 format, mono or stereo), converts it to the
// engine's rate with the sinc resampler (engine::resample, ADR 0031) if the
// rates differ, and returns the sound with the shape a fresh take gets (SPEED
// 1x at the take's tempo, engine::take_shape, ADR 0148) and the stored
// root. apply_to() makes it a zone's source with the stored root as its
// given root; publishing it shapes it and runs key detection again, as for
// a fresh take (the detected root replaces the stored one when it lands).
// Except (issue #25, ADR 0045): with expect_reloaded_take() called first, a
// stored root "by hand" is restored as a root by hand (detection still runs
// and is reported, but does not replace it), and the take stays linked to
// its library entry, so its later root changes rewrite its sidecar and its
// index entry.
// Sound files (OPEN FILE..., a drop; issue #21, sound_file.hpp) load on the
// same thread (load_file), and so do conversions after a device rate change
// (reconvert).
//
// Threads: open / take_written / load / load_file / reconvert only queue the work; it runs on the
// index's own thread (or in process(), with the thread off, for tests),
// never on the audio thread or the message thread. entries(), revision()
// and last_open() may be called from any thread but the audio thread.

#include <pun/engine/engine.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/platform/sound_file.hpp>
#include <pun/platform/take_library.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pun::platform {

// One row of RECENT SOUNDS.
struct RecentSound {
    std::string name;                   // the sidecar's stem, e.g. "take-20261123-142501-123-t1"
    std::filesystem::path metadata;     // the sidecar
    std::filesystem::path audio;        // its WAV, next to it
    bool audio_missing = false;         // listed, but loading it fails
    std::int64_t sidecar_time = 0;      // the sidecar's last write time when it was read (file clock ticks)
    TakeMetadata take;                  // bars, root, kept_at, rate, ...
};

struct RecentSoundsSettings {
    std::filesystem::path folder;       // the take library's folder
    bool background = true;             // a worker thread; off: process() does the work (tests)
};

// What the last open did.
struct RecentSoundsOpen {
    bool done = false;                  // an open has finished
    bool index_found = false;           // an index file was read and used
    bool rebuilt = false;               // it was missing or broken: rebuilt from the sidecars
    std::string why;                    // "", "NO INDEX", "INDEX BROKEN: ..."
    std::size_t entries = 0;
    std::size_t sidecars_read = 0;      // sidecars parsed: new, changed, or all on a rebuild
    std::size_t sidecars_skipped = 0;   // broken sidecars, not listed
    std::size_t audio_missing = 0;      // listed, flagged
    bool index_written = false;
    std::string index_error;            // why the index could not be written
    double milliseconds = 0.0;          // the whole open
};

// A take read back from the library (LoadedSound, sound_file.hpp): origin
// take, SPEED 1x shape (ADR 0148) and 1/16 snap, the stored root, the WAV as read kept as its
// original. Any thread but the audio thread (reads the file, allocates). An
// engine_rate of 0 or less keeps the file's rate. Never throws.
[[nodiscard]] LoadedSound load_recent_sound(const RecentSound& entry, double engine_rate);

// Before publishing a take loaded from RECENT SOUNDS (issue #25, ADR 0045):
// announces it to the engine (Engine::expect_reloaded_take), with its stored
// root as a root by hand if the sidecar says "by hand", and links it to
// `library` (TakeLibrary::adopt; none if null), so its root changes rewrite
// its sidecar, and through the listener its index entry. It is never
// written as a new take. `previous`: the id a former copy of the same take
// was linked under (a conversion after a device rate change); its last
// root, from the library, replaces the stored one. Returns the id; 0 and
// nothing done for a file or a failed load. Not the audio thread.
std::uint64_t expect_reloaded_take(engine::Engine& engine, TakeLibrary* library, const LoadedSound& loaded,
                                   std::uint64_t previous = 0);

// After a device rate change (issues #21, #27; ADR 0041, 0049): publishes
// `converted` (reconvert_sound() of what the project's sound `slot`, A or B,
// holds) in its place, and keeps `project` as published. The sound's source
// and sample become the converted sound, its shape the converted shape (S
// and E scaled), and its loop points are scaled to the new length as S and E
// are; its root, the other sound and the rest of the zone stay. A reloaded
// take stays linked to its sidecar (expect_reloaded_take with `previous`, the
// id its former copy was linked under), and a root set by hand on the former
// copy, take or file, is set again on the new one. Returns the take's new id
// (0 for a file); nothing done and 0 if `converted` is not ok. Not the audio
// thread.
std::uint64_t publish_reconverted(engine::Engine& engine, TakeLibrary* library, engine::ProjectSnapshot& project,
                                  engine::SoundSlot slot, const LoadedSound& converted, std::uint64_t previous = 0);

class RecentSounds {
public:
    static constexpr const char* index_file_name = "recent-sounds-index.json";

    // Queues the first open (the worker starts at once when background).
    explicit RecentSounds(RecentSoundsSettings settings);
    // Does what is queued, then stops the thread.
    ~RecentSounds();

    RecentSounds(const RecentSounds&) = delete;
    RecentSounds& operator=(const RecentSounds&) = delete;

    // Queue: read the index again and check it against the folder.
    void open();
    // Queue: a write of the take library (its listener). A written take or a
    // rewritten sidecar updates its row and the index; failures are ignored.
    void take_written(const TakeWrite& write);
    // Queue: load an entry; `done` is called on the worker thread (or in
    // process()) with the result.
    using LoadDone = std::function<void(const LoadedSound&)>;
    void load(const RecentSound& entry, double engine_rate, LoadDone done);
    // Queue: load a sound file (load_sound_file, issue #21) on the same
    // thread. It is not a take: the index does not change.
    void load_file(const std::filesystem::path& path, double engine_rate, double tempo_bpm,
                   std::uint32_t beats_per_bar, LoadDone done);
    // Queue: convert a loaded sound again from its original after a device
    // rate change (reconvert_sound).
    void reconvert(LoadedSound loaded, const engine::SoundShape& shape, double engine_rate, LoadDone done);

    // With the background thread off: does all the queued work now.
    bool process();
    // Waits until nothing is queued or running; true if so.
    bool wait_until_idle(std::chrono::milliseconds timeout);

    // Newest first (kept_at, then name).
    [[nodiscard]] std::vector<RecentSound> entries() const;
    [[nodiscard]] std::size_t size() const;
    // Bumped every time the entries change.
    [[nodiscard]] std::uint64_t revision() const noexcept { return revision_.load(std::memory_order_acquire); }
    [[nodiscard]] RecentSoundsOpen last_open() const;
    [[nodiscard]] const std::filesystem::path& folder() const noexcept { return settings_.folder; }
    [[nodiscard]] std::filesystem::path index_path() const { return settings_.folder / index_file_name; }

private:
    using Job = std::function<void()>;
    void queue(Job job);
    void run();
    bool work_once(std::unique_lock<std::mutex>& lock);

    void do_open();
    void do_update(const TakeWrite& write);
    std::string write_index(const std::vector<RecentSound>& entries) const; // empty, or why not
    void publish(std::vector<RecentSound> entries); // sorts, swaps in, bumps the revision

    RecentSoundsSettings settings_;

    mutable std::mutex mutex_;          // the job queue
    std::condition_variable wake_;
    std::condition_variable idle_;
    std::deque<Job> jobs_;
    bool busy_ = false;
    bool stopping_ = false;

    mutable std::mutex data_mutex_;     // entries_ and last_open_
    std::vector<RecentSound> entries_;
    RecentSoundsOpen last_open_;
    std::atomic<std::uint64_t> revision_{0};

    std::thread thread_;                // last: started after everything above
};

} // namespace pun::platform
