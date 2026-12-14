// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// HUM's SING (issue #357; ADR 0375, 0385): the input, recorded for 1, 2, 4
// or 8 bars on the beat, as a HumSource. The plain part, unit tested without
// a window; the app's HumPanel draws it.
//
// - It reads what is there already: every track on an input keeps listening
//   (ListenBuffer, ADR 0021), so a recording is a copy out of that buffer,
//   taken frame by frame as it fills. Nothing is written into the engine but
//   the click's bars: the track's sound, its takes, a REC or a KEEP running
//   and the set stay as they are.
// - The input: the selected track's, or, when it listens to none, the first
//   track's that does.
// - The time: the transport playing, bar 1 is the grid's next bar line. Else
//   a bar of clicks from the next bar line, then bar 1, the click going on to
//   the end (Engine::set_click_bars); the transport isn't started. The bar
//   lines are the engine's own (TransportView::bar_lines), the frames shifted
//   by the input latency as a take's.
// - It ends by itself at the last bar line; a tempo changed meanwhile moves
//   the bar lines, and the recording's tempo is then the one its bars have on
//   average.
// - The input gone (another device, unplugged, the track's source changed)
//   ends it with nothing kept, and says so; so does silence.
//
// Message thread.

#include <pun/engine/listen_buffer.hpp>
#include <pun/engine/track.hpp>
#include <pun/ui/hum_preview.hpp>
#include <pun/ui/view_state.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace pun::ui {

class ViewModel;

// The track whose input SING records: `preferred`, else the first one that
// listens to an input the device has.
[[nodiscard]] std::optional<std::size_t> sing_track(const ViewState& state, std::size_t preferred) noexcept;

// Why there is nothing to record, and what to do about it, in plain words.
struct SingProblem {
    std::string title;
    std::array<std::string, 2> text;
    bool settings = false; // AUDIO SETTINGS is the way
    friend bool operator==(const SingProblem&, const SingProblem&) = default;
};
// Now, for the selected track (`label`: "T01", as the TRACKS row names it).
[[nodiscard]] std::optional<SingProblem> sing_problem(const ViewState& state, const std::string& label);

enum class SingPhase : std::uint8_t {
    idle,
    waiting,   // for bar 1's line, with the count-in when stopped
    recording, // and the last frames on their way (bars_left 0)
};

// What the panel draws.
struct SingView {
    static constexpr int wave_per_second = 100;
    SingPhase phase = SingPhase::idle;
    bool playing = false; // the transport: no count-in
    std::uint32_t bars = 4;
    std::uint32_t beats_per_bar = 4;
    std::uint32_t beats_left = 0; // waiting: to bar 1 (1: the next beat)
    std::uint32_t bars_left = 0;  // recording: with the one running
    double progress = 0.0;        // recording: 0..1
    float level = 0.0f;           // the input's peak
    std::string input;            // "IN 1-2"; empty: none
    std::vector<float> wave;      // recorded so far: a peak per 10 ms, over 0..progress
    std::optional<SingProblem> problem; // idle: instead of the invitation
};

class HumSinger {
public:
    // Starts a recording of `bars` (1, 2, 4, 8; else 4), dropping the one
    // running. False when there is a problem (view() has it).
    bool start(ViewModel& model, std::uint32_t bars, const std::string& label);
    // Another length, while it waits for bar 1.
    void set_bars(ViewModel& model, std::uint32_t bars);
    // Nothing is kept; the click stops.
    void cancel(ViewModel& model);
    [[nodiscard]] SingPhase phase() const noexcept { return phase_; }
    [[nodiscard]] bool active() const noexcept { return phase_ != SingPhase::idle; }
    // Once per frame, after ViewModel::update: copies what came in. The
    // recording, once its last frame is here (phase idle again).
    [[nodiscard]] std::optional<HumSource> update(ViewModel& model);
    [[nodiscard]] SingView view(const ViewModel& model, std::uint32_t bars, const std::string& label) const;

private:
    void fail(ViewModel& model, SingProblem problem);
    void stop(ViewModel& model);
    void click(ViewModel& model) const;
    bool copy(std::int64_t to); // buffer frames up to `to`; false: gone

    SingPhase phase_ = SingPhase::idle;
    std::optional<SingProblem> failure_; // how the last one ended
    std::size_t track_ = 0;
    engine::TrackSource source_;
    std::shared_ptr<const engine::ListenBuffer> buffer_;
    std::uint32_t bars_ = 4;
    std::uint32_t click_bar_ = 0; // the grid bar the click starts on
    std::uint32_t start_bar_ = 0; // bar 1
    std::int64_t latency_ = 0;
    std::int64_t start_ = 0; // bar 1, engine sample time
    std::int64_t next_ = 0;  // the next buffer frame to copy
    std::vector<float> data_[2];
    std::vector<float> wave_;
    std::int64_t wave_frames_ = 0; // frames in wave_
    float peak_ = 0.0f;
};

// The words. "WAITING FOR THE BEAT", "COUNT-IN", "RECORDING"; idle: empty.
[[nodiscard]] std::string sing_status_text(const SingView& view);
// "4 BARS LEFT", "LAST BAR", "" (the last frames).
[[nodiscard]] std::string sing_left_text(const SingView& view);
// Idle: what SING does now, and how to sing.
[[nodiscard]] std::array<std::string, 2> sing_invitation(const SingView& view);
// In the FROM row: the input, and the headphones.
[[nodiscard]] std::string sing_from_note(const SingView& view);

// The demo states that show SING itself (else none).
[[nodiscard]] std::optional<SingPhase> hum_demo_phase(const HumDemo& demo) noexcept;
// --demo-hum=ready, waiting, recording: how|recording: how the panel looks then, without a device.
[[nodiscard]] SingView demo_sing_view(SingPhase phase);

} // namespace pun::ui
