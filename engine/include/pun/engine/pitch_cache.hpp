// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The pitch cache (ADR 0027, issue #9): a pitch-shifted copy of the zone's
// sound per key, rendered off the audio thread at full quality
// (render_pitch_shifted, pitch_shifter.hpp) and published to the audio
// thread by snapshot swap, one key at a time as each is ready. A cached key
// plays its copy through the plain voice path: no shifter, no added delay.
//
// What is rendered, in order (one key per render_next()):
//   1. keys being played that have no current copy (reported by the audio
//      thread through note_played(); nearest the root first);
//   2. keys requested by the caller (request_keys(); a stand-in for the
//      keys in the track's clips), in the order given;
//   3. outward from the root: +1, -1, +2, -2, ... up to +-range_semitones
//      (the root itself only with a fine tune: without one it plays the
//      sound as is and needs no copy).
// Keys are MIDI notes 0-127; a key is rendered once per sound.
//
// The sound is (sample, root key, fine tune). set_sound() with any of them
// changed invalidates the cache: a new generation starts, and the copies of
// the old one stay in the published set, playable (the voice pool plays
// them only where it may not play a live shifter, as "stale"), until each is
// replaced by a copy of the new sound; once nothing is left to render the
// remaining old copies are dropped. A copy is freed when the last PitchSet
// holding it is deleted, which happens on the housekeeping thread (collect())
// or on the cache's own thread, never on the audio thread: the audio thread
// only reads PitchSets through raw pointers (see Engine for how a voice
// keeps the set it plays from alive).
//
// Threads:
//   - control thread: set_sound(), request_keys(), stats and diagnostics;
//   - the cache's own thread (settings.background) or the caller
//     (render_next(), render_all() when not background): renders;
//   - audio thread: exchange().acquire...(), note_played();
//   - housekeeping thread: collect().
// Renders run outside the cache's lock, so set_sound() and request_keys()
// never wait for a render; a render of an outdated sound is cancelled
// within one chunk (PitchRenderSettings::chunk_frames).

#include <pun/engine/mutex.hpp>
#include <pun/engine/pitch_shifter.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/snapshot_exchange.hpp>
#include <pun/engine/worker_pool.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <stop_token>
#include <thread>
#include <vector>

namespace pun::engine {

// Immutable once published: the copies the audio thread may play.
struct PitchSet {
    struct Entry {
        std::shared_ptr<const Sample> sample; // nullptr: no copy for this key
        std::uint64_t generation = 0;         // the sound it was rendered from
    };

    std::shared_ptr<const Sample> source; // the current sound (nullptr: none)
    std::uint8_t root_key = 60;
    double fine_tune_cents = 0.0;
    std::uint64_t generation = 0; // of the current sound; 0: none yet
    std::array<Entry, 128> keys{};

    // Audio thread. True if this set is for the sound `zone` plays.
    [[nodiscard]] bool matches(const SamplerZone& zone) const noexcept
    {
        return generation != 0 && source.get() == zone.sample.get() && root_key == zone.root_key &&
               fine_tune_cents == zone.fine_tune_cents;
    }
    // The same for one of the zone's sounds (A or B, issue #17).
    [[nodiscard]] bool matches(const SoundView& sound) const noexcept
    {
        return generation != 0 && source.get() == sound.sample && root_key == sound.root_key &&
               fine_tune_cents == sound.fine_tune_cents;
    }
    // A copy of the current sound for `note`, or nullptr.
    [[nodiscard]] const Sample* current(std::uint8_t note) const noexcept
    {
        const Entry& e = keys[note & 127];
        return e.generation == generation ? e.sample.get() : nullptr;
    }
    // Any copy for `note`, current or left from an older sound, or nullptr.
    [[nodiscard]] const Sample* any(std::uint8_t note) const noexcept { return keys[note & 127].sample.get(); }

    // Keymap mode (issue #196): the set of a keymap sound has no copies of
    // its own (source nullptr, keys empty) but one set per zone, each for
    // the zone's playable sample, root and fine tune, holding the copies of
    // the keys the zone covers. The zone sets live as long as this set.
    std::shared_ptr<const Keymap> keymap;
    std::vector<std::shared_ptr<const PitchSet>> zones;
    // Audio thread: zone k's set if this set is for `km`, else nullptr.
    [[nodiscard]] const PitchSet* zone(const Keymap* km, std::size_t k) const noexcept
    {
        return km != nullptr && keymap.get() == km && k < zones.size() ? zones[k].get() : nullptr;
    }
};

struct PitchCacheSettings {
    // Render on the cache's own thread. false: nothing is rendered until the
    // caller calls render_next() / render_all() (tests, offline renders,
    // benchmarks: deterministic).
    bool background = true;
    // How far step 3 of the order goes (semitones either side of the root).
    int range_semitones = 24;
    PitchRenderSettings render;
    // The background thread looks for new work this often when idle.
    std::chrono::milliseconds idle_poll{2};
    // Replaced PitchSets that may wait for collect().
    std::size_t retire_capacity = 64;
};

static_assert(std::atomic<std::uint64_t>::is_always_lock_free, "note_played() runs on the audio thread");

// The keymap copies' budget (issue #196, ADR 0228; issue #251, ADR 0294):
// one total shared by every cache of an engine. A keymap sound reserves the
// bytes of each copy as its key joins its plan (played or requested), and
// gives them back when its plan goes. Any thread; lock-free (the audio
// thread never uses it).
class KeymapBudget {
public:
    explicit KeymapBudget(std::size_t total_bytes) noexcept : total_(total_bytes) {}
    KeymapBudget(const KeymapBudget&) = delete;
    KeymapBudget& operator=(const KeymapBudget&) = delete;

    [[nodiscard]] std::size_t total() const noexcept { return total_; }
    // What the plans hold now.
    [[nodiscard]] std::size_t used() const noexcept { return used_.load(std::memory_order_relaxed); }
    // Takes `bytes` if they fit what is left; false (nothing taken) if not.
    bool reserve(std::size_t bytes) noexcept
    {
        std::size_t u = used_.load(std::memory_order_relaxed);
        do {
            if (bytes > total_ - u) {
                return false;
            }
        } while (!used_.compare_exchange_weak(u, u + bytes, std::memory_order_relaxed));
        return true;
    }
    void release(std::size_t bytes) noexcept { used_.fetch_sub(bytes, std::memory_order_relaxed); }

private:
    const std::size_t total_;
    std::atomic<std::size_t> used_{0};
};

class PitchCache {
public:
    struct Stats {
        std::uint64_t keys_rendered = 0;      // since construction
        std::uint64_t renders_cancelled = 0;  // outdated by set_sound() while rendering
        double last_render_seconds = 0.0;     // wall time of the last completed key
        double total_render_seconds = 0.0;    // of every completed key
        std::size_t cached_keys = 0;          // current copies in the published set
        std::size_t stale_keys = 0;           // copies of an older sound still in it
        std::size_t cached_bytes = 0;         // audio of every copy in the published set
    };

    // With `workers` (issue #29) and settings.background, it renders on the
    // pool's threads instead of its own: the pool must be started after and
    // stopped before the cache goes.
    explicit PitchCache(const PitchCacheSettings& settings = {}, WorkerPool* workers = nullptr);
    ~PitchCache(); // stops and joins the thread; frees every copy

    // Any thread: cancels a render in progress (within a chunk) and every
    // later one. For shutting down.
    void stop() noexcept { stopping_.store(true, std::memory_order_relaxed); }

    PitchCache(const PitchCache&) = delete;
    PitchCache& operator=(const PitchCache&) = delete;

    // Control thread. The sound the zone plays; a change of sample, root or
    // fine tune starts a new generation (see the top of this file) and
    // publishes a set for it at once. The same sound again does nothing.
    void set_sound(std::shared_ptr<const Sample> sample, std::uint8_t root_key, double fine_tune_cents);

    // Control thread (issue #196): the sound is the keymap `km` (nullptr:
    // none, as set_sound(nullptr)). Each zone gets its own set (PitchSet::
    // zones) and only keys its key range covers are rendered (not the root
    // without a fine tune; no range_semitones limit). A VARISPEED zone
    // (issue #261, ADR 0307) has no copies at all: its keys never join the
    // plan and it takes nothing of the budget (it reads its sample at the
    // pitch ratio).
    //
    // The plan (issue #251, ADR 0294): only keys that have been played
    // (note_played) or requested (request_keys), never every covered key
    // ahead of time. A key joins the plan when it is first played or
    // requested, for every zone covering it (any velocity); the keys that
    // join together are taken nearest their zone's root first (then by zone,
    // then key) while their copies (each the size of its zone's playable
    // sample) fit `budget`, and stop at the first that doesn't: the rest are
    // not cached (they play live, or not at all where the track may not;
    // another play tries again). Rendered in this order: keys being played
    // (nearest their root first), requested keys, then the rest of the plan
    // in the order it was taken. The keys played or requested are kept
    // across keymaps (an edit re-plans them), and keys requested before the
    // sound became a keymap count too; a new single sound (set_sound)
    // forgets them. A new keymap keeps the copies of zones that
    // play the same sample, S / E, root and fine tune as one of the old
    // keymap's. Returns the bytes the plan takes now. The same keymap and
    // budget again does nothing.
    std::size_t set_keymap(std::shared_ptr<const Keymap> km, std::shared_ptr<KeymapBudget> budget);
    // The same with a budget of its own of `budget_bytes`.
    std::size_t set_keymap(std::shared_ptr<const Keymap> km, std::size_t budget_bytes);
    // Control thread, diagnostics: the bytes the keymap plan takes.
    [[nodiscard]] std::size_t keymap_planned_bytes() const;
    // Control thread, diagnostics: whether zone k's key is in the plan, and
    // its current copy.
    [[nodiscard]] bool keymap_planned(std::size_t zone, std::uint8_t note) const;
    [[nodiscard]] std::shared_ptr<const Sample> zone_copy(std::size_t zone, std::uint8_t note) const;

    // Control thread. Keys to render after the keys being played, in this
    // order (replaces the previous request). A keymap's keys join its plan
    // (set_keymap) and stay in it.
    void request_keys(std::span<const std::uint8_t> notes);

    // Not the audio thread; only when not background. Renders the next key
    // (or drops the old sound's copies once nothing is left); false if there
    // was nothing to do.
    bool render_next();
    // Not the audio thread; only when not background. render_next() until
    // it returns false; returns the keys rendered.
    std::size_t render_all();
    // Not the audio thread: how many keys are left to render for the
    // current sound (keys being played, requested and in the range; each
    // once). For progress (an offline export's PREPARING, issue #157).
    [[nodiscard]] std::size_t pending_keys() const;
    // Control thread, background only: waits until nothing is left to
    // render (or `timeout`); true if idle.
    bool wait_until_idle(std::chrono::milliseconds timeout);

    // Audio thread. `note` was played without a current copy: render it
    // first. Lock-free.
    void note_played(std::uint8_t note) noexcept
    {
        played_[(note >> 6) & 1].fetch_or(std::uint64_t{1} << (note & 63), std::memory_order_relaxed);
    }

    // The audio thread acquires the published set from here (the engine).
    [[nodiscard]] SnapshotExchange<PitchSet>& exchange() noexcept { return exchange_; }

    // Housekeeping thread. Frees replaced sets (and copies nothing else
    // holds); returns how many sets.
    std::size_t collect() { return exchange_.collect(); }

    // Control thread. Diagnostics.
    [[nodiscard]] Stats stats() const;
    // The current copy for `note` (nullptr if none).
    [[nodiscard]] std::shared_ptr<const Sample> copy(std::uint8_t note) const;
    // The keys rendered for the current sound, in render order.
    [[nodiscard]] std::vector<std::uint8_t> render_order() const;
    [[nodiscard]] const PitchCacheSettings& settings() const noexcept { return settings_; }

private:
    struct Job {
        std::uint8_t note = 0;
        std::uint64_t generation = 0;
        std::shared_ptr<const Sample> source;
        double semitones = 0.0;
        int zone = -1; // keymap mode: the zone (issue #196)
    };
    // Keymap mode (issue #196): one zone's working set.
    struct ZoneWork {
        PitchSet set;                     // its copies (generation: current_'s)
        std::array<bool, 128> planned{};  // the keys in the plan
        // What it plays, to keep its copies under a new keymap.
        std::shared_ptr<const Sample> original;
        std::int64_t start = 0;
        std::int64_t end = -1;
    };

    // With mutex_ held.
    [[nodiscard]] bool needs(int note) const noexcept;
    [[nodiscard]] bool zone_needs(std::size_t zone, int note) const noexcept;
    [[nodiscard]] bool next_keymap_job(Job& job);
    void plan_keymap_locked(const std::array<bool, 128>& notes);
    void leave_keymap_locked();
    [[nodiscard]] bool next_job(Job& job);
    [[nodiscard]] bool has_stale_locked() const noexcept;
    void publish_locked();
    bool drop_stale_locked();

    bool render_next_impl();
    void notify();
    void run(std::stop_token stop);

    PitchCacheSettings settings_;
    SnapshotExchange<PitchSet> exchange_;

    mutable Mutex mutex_; // guards everything below except played_ and the thread
    PitchSet current_;    // what was last published
    std::uint64_t next_generation_ = 1;
    std::vector<std::uint8_t> requested_;
    std::array<bool, 128> played_pending_{}; // played keys taken from played_
    std::vector<std::uint8_t> order_;        // rendered for the current generation
    bool rendering_ = false;
    Stats stats_;
    // Keymap mode (issue #196): the keymap, its zones, its budget (and the
    // bytes the plan holds of it), the keys played or requested (issue
    // #251), and every planned (zone, key) in the order taken.
    std::shared_ptr<const Keymap> keymap_;
    std::shared_ptr<KeymapBudget> keymap_budget_;
    bool keymap_own_budget_ = false; // set_keymap(km, bytes)
    std::size_t keymap_bytes_ = 0;
    std::array<bool, 128> keymap_wanted_{};
    std::vector<ZoneWork> zone_work_;
    std::vector<std::pair<std::uint16_t, std::uint8_t>> keymap_order_;

    Mutex render_mutex_; // one render_next() at a time
    std::atomic<std::uint64_t> played_[2] = {0, 0};
    std::atomic<std::uint64_t> live_generation_{0}; // current_.generation, for cancelling renders
    std::atomic<bool> stopping_{false};
    bool wake_ = false; // guarded by mutex_
    std::condition_variable_any wake_cv_;
    WorkerPool* workers_ = nullptr;
    std::jthread thread_; // last: starts after everything above exists, stops first
};

} // namespace pun::engine
