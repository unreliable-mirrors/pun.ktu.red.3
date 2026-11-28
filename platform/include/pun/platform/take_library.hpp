// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Kept takes written to disk (issue #15, ADR 0021, 0039).
//
// The take library is the engine's TakeSink (engine/take_sink.hpp). Each
// kept take becomes two files in the library folder
// (%APPDATA%/pun.ktu.red.3/recent-sounds/ in the app; any folder in tests):
//
//   take-20261123-142501-123-t1.wav    the audio: RIFF/WAVE, 32-bit float
//                                      (format 3, with a fact chunk), the
//                                      take's rate and channels, interleaved
//   take-20261123-142501-123-t1.json   the metadata sidecar: length in bars,
//                                      take length, tempo, metre, root, when
//                                      it was kept, rate, channels, frames
//
// The name is the UTC time the take was kept, to the millisecond, and the
// track; "-2", "-3"... are added if that name is taken.
//
// Metadata goes in a sidecar, not in WAV chunks: the root arrives after the
// take (key detection, or a root by hand), and rewriting a small text file
// is cheap and atomic where rewriting up to 12 MB of audio is not. The
// sidecar is rewritten every time the take's root changes while it is the
// zone's source; its "root" says how it was found ("analyzing" until
// detection lands, then "detected", "unknown" or "by hand").
//
// Every file is written to a temporary name and then renamed, the audio
// first, then the sidecar: a sidecar on disk always has its complete audio
// next to it. (The RECENT SOUNDS index, #20, lists the sidecars.)
//
// Threads: take_kept / take_root only queue the work (they are called with
// engine locks held). The writing runs on the library's own thread (or in
// process(), with the background thread off), never on the audio thread.
// A failure (a full disk, a folder that cannot be made, an error while
// writing) is reported in last_write() and the stats, leaves no partial
// file behind, and never throws out of the library.

#include <pun/engine/take_sink.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace pun::platform {

struct TakeLibrarySettings {
    std::filesystem::path folder; // made when the first take is written
    bool background = true;       // a writer thread; off: process() writes (tests)
    // Bytes free on the folder's disk; nullopt if unknown (then writing is
    // tried). Default: std::filesystem::space. Tests set it to fake a full disk.
    std::function<std::optional<std::uintmax_t>(const std::filesystem::path&)> free_space;
    // Left free on the disk: a take that would leave less is not written.
    std::uintmax_t reserve_bytes = 16u * 1024u * 1024u;
};

// The result of one write.
struct TakeWrite {
    enum class Kind : std::uint8_t { take, root };
    Kind kind = Kind::take;
    bool ok = false;
    std::uint64_t id = 0;                // KeptTake::id
    std::filesystem::path audio;         // the WAV (planned, if it failed)
    std::filesystem::path metadata;      // the sidecar
    std::uintmax_t bytes = 0;            // the WAV's size
    double bars = 0.0;
    std::uint8_t root_note = 60;
    std::string root_state;              // as in the sidecar
    std::string error;                   // why it failed, e.g. "DISK FULL: 11.5 MB NEEDED, 3.2 MB FREE"

    // One line for a status display, e.g. "SAVED take-...-t1.wav (4.00 BARS, 11.5 MB)",
    // "SAVED take-...-t1.json: ROOT A2 (detected)", "NOT SAVED: DISK FULL: ...".
    [[nodiscard]] std::string describe() const;
};

class TakeLibrary final : public engine::TakeSink {
public:
    explicit TakeLibrary(TakeLibrarySettings settings);
    // Writes what is queued, then stops the thread.
    ~TakeLibrary() override;

    // %APPDATA%/pun.ktu.red.3/recent-sounds on Windows (JUCE's user
    // application data folder).
    [[nodiscard]] static std::filesystem::path default_location();

    // engine::TakeSink: queue only.
    void take_kept(const engine::KeptTake& take) override;
    void take_root(std::uint64_t id, const engine::TakeRoot& root) override;

    // With the background thread off: does all the queued work now. False if
    // there was none.
    bool process();
    // Waits until the queue is empty and nothing is being written.
    bool wait_until_idle(std::chrono::milliseconds timeout);

    [[nodiscard]] std::optional<TakeWrite> last_write() const;
    struct Stats {
        std::uint64_t takes_written = 0;
        std::uint64_t roots_written = 0; // sidecar rewrites
        std::uint64_t failures = 0;
    };
    [[nodiscard]] Stats stats() const;
    [[nodiscard]] const std::filesystem::path& folder() const noexcept { return settings_.folder; }
    // The files of a take, once written (empty paths otherwise).
    [[nodiscard]] TakeWrite files(std::uint64_t id) const;

    // Called after every write (ok or not), on the thread that wrote it (the
    // library's own, or process()'s caller), with no library lock held; the
    // write counts as busy until it returns. The RECENT SOUNDS index (#20)
    // listens here. Replacing it waits for a call in progress to finish;
    // set an empty one before the listener goes away.
    void set_listener(std::function<void(const TakeWrite&)> listener);

    // A take read back from the library (RECENT SOUNDS; issue #25, ADR
    // 0045), linked under `id` (Engine::expect_reloaded_take): its roots
    // from the engine rewrite `sidecar`, as for a take kept this session,
    // and the listener hears each rewrite (so the index follows). Its audio
    // is never written again. `stored` is the root the sidecar holds (its
    // state as in the sidecar: "detected", "by hand", ...). Two roots are
    // not written: one still analysing ("given", analysing: the stored root
    // stays until a result or a root by hand lands), and one the sidecar
    // already holds. Call it before the take is published.
    void adopt(std::uint64_t id, const std::filesystem::path& audio, const std::filesystem::path& sidecar,
               double bars, const std::string& stored_state, std::uint8_t stored_note, double stored_cents);
    // The take's root as last heard from the engine (an adopted take: the
    // stored one until then); nullopt if none, or the id is unknown.
    [[nodiscard]] std::optional<engine::TakeRoot> root(std::uint64_t id) const;

private:
    struct Entry {
        engine::KeptTake take;           // the sound is dropped once written
        engine::TakeRoot root;
        bool have_root = false;
        bool written = false;            // the take's files are on disk
        bool root_dirty = false;         // the sidecar is behind the root
        bool adopted = false;            // read back from the library (adopt)
        std::string disk_state;          // adopted: the root the sidecar holds
        std::uint8_t disk_note = 60;
        double disk_cents = 0.0;
        TakeWrite files;
    };

    void run();
    bool work_once(std::unique_lock<std::mutex>& lock); // false if nothing to do
    TakeWrite write_take(const engine::KeptTake& take, const std::optional<engine::TakeRoot>& root);
    TakeWrite write_root(const Entry& entry, const engine::TakeRoot& root);
    void report(std::unique_lock<std::mutex>& lock, const TakeWrite& w); // calls the listener unlocked

    TakeLibrarySettings settings_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable idle_;
    std::deque<std::uint64_t> to_write_;  // ids of takes to write, in order
    std::map<std::uint64_t, Entry> entries_;
    bool busy_ = false;
    bool stopping_ = false;
    std::optional<TakeWrite> last_;
    Stats stats_;
    std::mutex listener_mutex_;           // held while the listener runs (not mutex_)
    std::function<void(const TakeWrite&)> listener_;
    std::thread thread_;                  // last: started after everything above
};

// A take's metadata, read back from its sidecar (tests now; RECENT SOUNDS, #20, later).
struct TakeMetadata {
    int version = 0;
    std::string audio;                   // the WAV's file name, next to the sidecar
    std::string kept_at;                 // ISO 8601, UTC, e.g. "2026-11-23T14:25:01.123Z"
    std::int64_t kept_at_unix_ms = 0;
    std::uint32_t track = 0;             // 0-based
    double bars = 0.0;                   // exact length in bars
    std::uint32_t take_bars = 0;         // the take length kept
    double tempo_bpm = 0.0;
    std::uint32_t beats_per_bar = 0;
    bool at_press = false;
    double sample_rate = 0.0;
    std::uint32_t channels = 0;
    std::int64_t frames = 0;
    double seconds = 0.0;
    std::int64_t padded_frames = 0;
    std::string root_state;              // "analyzing", "detected", "unknown", "by hand", "given"
    int root_note = 60;
    std::string root_name;               // C3 = 60
    double root_cents = 0.0;
};

[[nodiscard]] std::optional<TakeMetadata> read_take_metadata(const std::filesystem::path& sidecar);

// "C3" for 60, "A#-1" for 10 (C3 = 60, ADR 0021).
[[nodiscard]] std::string take_note_name(int note);

} // namespace pun::platform
