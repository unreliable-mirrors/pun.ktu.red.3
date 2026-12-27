// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// EXPORT's worker (issue #160; ADR 0182, 0183, 0184, 0185): the offline
// render (engine::ExportRender) feeding the file writer
// (platform::ExportWriter), on a thread of its own below the audio
// thread's priority (juce::Thread, Priority::low). The live engine and its
// audio thread are not touched: the render runs in an engine of its own.
//
// - The set is a snapshot, captured on the message thread as a save does
//   (SetSession::capture) before the job is made.
// - Stems: the writer opens its files in begin(), but the render reports
//   which tracks were silent only at its end (their peaks). So every
//   track's stem is written, and once the writer has finished (the files
//   renamed) the silent tracks' files are deleted. A cancel or a failure
//   leaves nothing (the writer removes what it wrote).
// - Progress: PREPARING n/N, then the render's frames, then (normalize)
//   the writer's second pass; cancel() stops both, from any thread.
//
// The outcome is read on the message thread once finished() says so.
//
// Issue #469 (ADR 0492): a library of its own (export_job), with no GUI
// code, linked by the app's EXPORT panel and by punk-render, the command
// line renderer. Both make their job's spec with export_job_spec(), so the
// same set and choices give the same files.

#include <pun/engine/scene.hpp>

#include <pun/engine/export_render.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/platform/export_writer.hpp>
#include <pun/ui/export_panel.hpp>

#include <atomic>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pun::app {

struct ExportJobSpec {
    engine::SetState set;
    engine::ExportSettings render;  // the range, tail, rate, stems
    platform::ExportSettings write; // the folder, names, format, normalize (the stems are listed at begin)
    std::vector<ui::ExportTrackName> track_names; // per engine track (the stems' numbers and names)
};

// The writer's format for EXPORT's choices (the format, and the rate it
// goes out at: export_effective_rate).
[[nodiscard]] platform::ExportFormat export_format(const ui::ExportChoices& choices);

// What EXPORT's RENDER hands its job: the set (captured), the render's
// settings for the range (export_render_settings; `selected` the chain
// step, `scene` and `scene_bars` SCENE's), the writer's (`folder`,
// `set_name`, `stamp`, the format, normalize) and every track's stem name.
[[nodiscard]] ExportJobSpec export_job_spec(engine::SetState set, const ui::ExportChoices& choices,
                                            ui::ExportRangeChoice effective, std::optional<std::size_t> selected,
                                            engine::SceneId scene, std::uint32_t scene_bars, double set_rate,
                                            std::filesystem::path folder, std::string set_name,
                                            const platform::ExportStamp& stamp);

// The set's own tracks, by engine track (issue #477): the TRACKS row's; a
// set without a row, the engine's tracks up to the last that holds anything
// (at least one), as punk-render's --mute numbers them. Only these count in
// ExportOutcome::silent: the engine's empty slots are left out unspoken.
[[nodiscard]] std::vector<bool> export_own_tracks(const engine::SetState& set);

struct ExportOutcome {
    enum class Status : std::uint8_t { done, cancelled, failed };
    Status status = Status::failed;
    std::string reason; // failed: in capitals, for EXPORT FAILED: <reason>
    std::filesystem::path mix;
    std::filesystem::path stems_folder;
    std::vector<std::filesystem::path> files; // the mix, then the stems written (the silent ones gone)
    std::size_t silent = 0;                   // the set's own silent tracks left out (export_own_tracks)
    double seconds = 0.0;                     // the mix's length
};

class ExportJob {
public:
    explicit ExportJob(ExportJobSpec spec);
    ~ExportJob(); // cancels a running export and waits for it (it cleans up)

    ExportJob(const ExportJob&) = delete;
    ExportJob& operator=(const ExportJob&) = delete;

    // The worker, at low priority. Once.
    void start();
    // Any thread: the render and the writer stop soon; the outcome is
    // cancelled (nothing left on disk).
    void cancel() noexcept;
    [[nodiscard]] bool started() const noexcept { return started_; }
    [[nodiscard]] bool finished() const noexcept { return finished_.load(std::memory_order_acquire); }
    [[nodiscard]] ui::ExportRunProgress progress() const noexcept;
    // Once finished().
    [[nodiscard]] const ExportOutcome& outcome() const noexcept { return outcome_; }

    // The whole export on the caller's thread (what the worker runs; tests).
    ExportOutcome run_here();

private:
    class Worker;
    class Sink;

    ExportJobSpec spec_;
    engine::ExportRender render_;
    std::vector<bool> own_tracks_; // export_own_tracks(spec's set)
    std::unique_ptr<Worker> worker_;
    bool started_ = false;
    std::atomic<bool> cancel_{false};
    std::atomic<bool> writing_{false};
    std::atomic<float> write_fraction_{0.0f};
    std::atomic<bool> finished_{false};
    ExportOutcome outcome_;
};

} // namespace pun::app
