#pragma once

// The engine's render entry point (ADR 0003, 0007, 0008, 0016; issue #3).
//
// One Engine is one complete, independent instrument: it owns its command
// and event queues, snapshot exchange, housekeeping thread, audio-thread
// guard and transport clock. Nothing is global (ADR 0007), so any number of
// engines can live and render in one process. The device callback and
// offline export call the same render() (ADR 0003, 0008).
//
// Threads:
//   - control thread: constructs, prepare()s, push_command()s,
//     publish()es snapshots, pop_event()s, destroys. (One thread for all of
//     these, or hand over with proper synchronisation.)
//   - audio thread: render(). Never concurrently with prepare() or the
//     destructor. Follows the real-time rules: no allocation, locks, I/O or
//     waiting; checked in debug builds by the engine's AudioThreadGuard.
//   - housekeeping thread (owned): frees replaced snapshots.
//
// Per engine block (render() splits a call into blocks of at most
// max_block_size frames):
//   1. pick up the latest snapshot (SnapshotExchange::acquire);
//   2. Clock::begin_block;
//   3. drain the command queue into the schedule: a command popped in this
//      block with sample_offset k is due at engine sample time
//      block_start + k, whether or not k is inside this block (ADR 0016);
//   4. post a playhead event (transport position at the block's first frame);
//   5. render, splitting the block at every due command so each takes effect
//      at exactly its sample; commands due at the same sample apply in queue
//      order;
//   6. sample_time += frames.
//
// Time comes only from the sample counter (ADR 0008): "engine sample time"
// is the number of frames rendered since the last prepare().

#include <pun/engine/audio_thread_guard.hpp>
#include <pun/engine/clock.hpp>
#include <pun/engine/command.hpp>
#include <pun/engine/event.hpp>
#include <pun/engine/housekeeping_thread.hpp>
#include <pun/engine/project_snapshot.hpp>
#include <pun/engine/snapshot_exchange.hpp>
#include <pun/engine/test_tone.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace pun::engine {

struct EngineConfig {
    std::size_t command_capacity = 1024;  // UI -> audio queue
    std::size_t event_capacity = 4096;    // audio -> UI queue; events are dropped when full
    std::size_t schedule_capacity = 1024; // commands held for a later sample
    std::size_t snapshot_retire_capacity = 64;
    std::chrono::milliseconds housekeeping_period{5};

    // Transport clock to follow instead of the engine's own InternalClock
    // (a host or external sync clock). Not owned; must outlive the engine.
    Clock* clock = nullptr;

    // Debug builds: where audio-thread violations go (nullptr: print and
    // abort). Ignored in release builds.
    ViolationHandler violation_handler = nullptr;
    void* violation_context = nullptr;
};

class Engine {
public:
    explicit Engine(const EngineConfig& config = {});
    ~Engine();

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    // Control thread, not while rendering. Allocates everything render()
    // needs. May be called again with another rate or size: the sound state
    // is reset (sources silenced, scheduled commands discarded), engine
    // sample time restarts at 0, the clock is re-prepared (the internal
    // clock keeps its beat position, tempo and play state), and commands
    // still in the queue and the current snapshot carry over.
    // Throws std::invalid_argument unless sample_rate > 0 and
    // max_block_size > 0.
    void prepare(double sample_rate, std::uint32_t max_block_size);

    // Audio thread. Writes `frames` frames to each of `channels` caller-owned
    // buffers (outputs[c][0..frames)); a null channel pointer is skipped.
    // `frames` may differ on every call; calls longer than max_block_size
    // are a contract violation (asserted in debug) but render correctly as
    // several blocks. Before prepare() it writes silence.
    void render(float* const* outputs, std::uint32_t channels, std::uint32_t frames) noexcept;

    // Control thread. False if the command queue is full (nothing queued).
    [[nodiscard]] bool push_command(const Command& command) noexcept { return commands_.try_push(command); }

    // Control thread. The engine picks it up at the start of a block.
    void publish(std::unique_ptr<const ProjectSnapshot> snapshot) { exchange_.publish(std::move(snapshot)); }

    // Control thread. False when there is no event.
    [[nodiscard]] bool pop_event(Event& event) noexcept { return events_.try_pop(event); }

    [[nodiscard]] bool is_prepared() const noexcept { return prepared_; }
    [[nodiscard]] double sample_rate() const noexcept { return sample_rate_; }
    [[nodiscard]] std::uint32_t max_block_size() const noexcept { return max_block_size_; }

    // Frames rendered since prepare(). Read on the audio thread, or while
    // not rendering.
    [[nodiscard]] std::int64_t sample_time() const noexcept { return sample_time_; }

    // The clock the engine follows, and its own internal clock (the same
    // object unless EngineConfig::clock was set). Use from the audio thread,
    // or while not rendering.
    [[nodiscard]] Clock& clock() noexcept { return *clock_; }
    [[nodiscard]] InternalClock& internal_clock() noexcept { return internal_clock_; }

    // Diagnostics, readable from any thread.
    // Events lost because the event queue was full.
    [[nodiscard]] std::uint64_t dropped_events() const noexcept
    {
        return dropped_events_.load(std::memory_order_relaxed);
    }
    // Blocks that left commands in the queue because the schedule was full.
    // Nothing is lost: they are taken in a later block, and their offset
    // then counts from that block.
    [[nodiscard]] std::uint64_t schedule_overflows() const noexcept
    {
        return schedule_overflows_.load(std::memory_order_relaxed);
    }

private:
    struct Scheduled {
        std::int64_t due;
        Command command;
    };

    void render_block(float* const* outputs, std::uint32_t channels, std::uint32_t out_offset,
                      std::uint32_t frames) noexcept;
    void drain_commands() noexcept;
    void apply(const Command& command, std::int64_t now) noexcept;
    void post(const Event& event) noexcept;
    void post_transport(std::int64_t now) noexcept;

    AudioThreadGuard guard_;
    InternalClock internal_clock_;
    Clock* clock_;

    CommandQueue commands_;
    EventQueue events_;

    // Commands waiting for their sample, sorted latest-first, so the next
    // due one is at the back. Fixed capacity, allocated at construction.
    std::unique_ptr<Scheduled[]> schedule_;
    std::size_t schedule_capacity_;
    std::size_t schedule_count_ = 0;

    SnapshotExchange<ProjectSnapshot> exchange_;
    // After exchange_: destroyed first, so its last collect() sees a live exchange.
    std::unique_ptr<HousekeepingThread> housekeeping_;

    std::vector<float> scratch_; // one block of mono mix, sized in prepare()
    TestTone tone_;

    double sample_rate_ = 0.0;
    std::uint32_t max_block_size_ = 0;
    std::int64_t sample_time_ = 0;
    bool prepared_ = false;

    std::atomic<std::uint64_t> dropped_events_{0};
    std::atomic<std::uint64_t> schedule_overflows_{0};
};

} // namespace pun::engine
