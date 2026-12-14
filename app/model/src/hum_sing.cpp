// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/hum_sing.hpp>

#include <pun/engine/take.hpp>
#include <pun/ui/sound_in.hpp>
#include <pun/ui/tracks_row.hpp>
#include <pun/ui/view_model.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <span>
#include <utility>

namespace pun::ui {

namespace {

constexpr float silent_peak = 0.001f; // -60 dBFS, as a take's

bool usable(const ViewState& state, std::size_t track) noexcept
{
    if (track >= max_tracks) {
        return false;
    }
    const auto& source = state.tracks[track].source;
    return source.kind == engine::SourceKind::input && state.input_channels > 0 &&
           !source_lost(source, state.input_channels);
}

std::string bars_word(std::uint32_t bars)
{
    return std::to_string(bars) + (bars == 1 ? " BAR" : " BARS");
}

SingProblem stopped_problem()
{
    return {"THE INPUT WENT AWAY",
            {"NOTHING WAS RECORDED. CHECK THE MICROPHONE AND THE DEVICE,", "THEN TAP SING ONCE MORE."},
            true};
}

SingProblem silent_problem(const std::string& input)
{
#if defined(__APPLE__)
    const char* allow = "IN MACOS: SYSTEM SETTINGS, PRIVACY & SECURITY, MICROPHONE.";
#elif defined(_WIN32)
    const char* allow = "WINDOWS CAN BLOCK IT: SETTINGS, PRIVACY & SECURITY, MICROPHONE.";
#else
    const char* allow = "ANOTHER INPUT DEVICE IS PICKED IN AUDIO SETTINGS.";
#endif
    return {"NOTHING CAME IN ON " + input,
            {"IS THE MICROPHONE ON, TURNED UP AND PLUGGED INTO " + input + "?", allow},
            true};
}

} // namespace

std::optional<std::size_t> sing_track(const ViewState& state, std::size_t preferred) noexcept
{
    if (usable(state, preferred)) {
        return preferred;
    }
    for (std::size_t t = 0; t < max_tracks; ++t) {
        if (usable(state, t)) {
            return t;
        }
    }
    return std::nullopt;
}

std::optional<SingProblem> sing_problem(const ViewState& state, const std::string& label)
{
    if (state.input_refused) {
        return SingProblem{std::string(input_refused_status), {std::string(input_refused_text), {}}, false};
    }
    if (state.input_channels < 0) {
        return SingProblem{"NO AUDIO DEVICE IS OPEN",
                           {"PLUG IN A MICROPHONE OR AN AUDIO INTERFACE,", "THEN CHOOSE IT IN AUDIO SETTINGS."},
                           true};
    }
    if (state.input_channels == 0) {
        return SingProblem{"THE AUDIO DEVICE HAS NO INPUT",
                           {"PLUG IN A MICROPHONE, THEN CHOOSE IT", "AS THE INPUT IN AUDIO SETTINGS."},
                           true};
    }
    if (sing_track(state, state.selected)) {
        return std::nullopt;
    }
    const auto& source = state.tracks[state.selected < max_tracks ? state.selected : 0].source;
    const std::string how = "HOLD " + label + " IN THE TRACKS ROW AND TAP SOURCE FOR ANOTHER INPUT,";
    if (source.kind == engine::SourceKind::input) {
        return SingProblem{source_text(source) + " ISN'T ON THIS DEVICE",
                           {how, "OR CHOOSE THE DEVICE THAT HAS IT IN AUDIO SETTINGS."},
                           true};
    }
    return SingProblem{"NO TRACK LISTENS TO AN INPUT",
                       {"HOLD " + label + " IN THE TRACKS ROW", "AND TAP SOURCE UNTIL IT SHOWS YOUR INPUT: IN 1-2."},
                       false};
}

// ---------------------------------------------------------------------------
// The recording

void HumSinger::click(ViewModel& model) const
{
    model.set_click_bars(click_bar_, start_bar_ + bars_);
}

bool HumSinger::start(ViewModel& model, std::uint32_t bars, const std::string& label)
{
    cancel(model);
    const auto& state = model.state();
    if (sing_problem(state, label)) {
        return false; // view() says it for as long as it lasts
    }
    track_ = sing_track(state, state.selected).value_or(0);
    const auto listens = model.track_listens(track_);
    if (listens.buffer == nullptr) {
        failure_ = stopped_problem(); // the device hasn't started
        return false;
    }
    source_ = listens.source;
    buffer_ = listens.buffer;
    latency_ = std::max<std::int64_t>(0, model.input_latency());
    bars_ = engine::is_take_length(bars) ? bars : engine::default_take_bars;
    const auto& t = state.transport;
    if (t.playing) {
        click_bar_ = start_bar_ = t.bar + 1; // the click only sounds should it stop
    } else {
        // The count-in on the next bar line, or the one after it when that
        // is too close to be heard as its first beat.
        const double position = model.grid_beat_position();
        const double beats = std::max(1u, t.beats_per_bar) - t.beat - (position - std::floor(position));
        const double tempo = t.grid_tempo_bpm > 0.0f ? static_cast<double>(t.grid_tempo_bpm) : 120.0;
        click_bar_ = t.bar + (beats * 60.0 / tempo < 0.1 ? 2 : 1);
        start_bar_ = click_bar_ + 1;
    }
    click(model);
    phase_ = SingPhase::waiting;
    return true;
}

void HumSinger::set_bars(ViewModel& model, std::uint32_t bars)
{
    if (phase_ == SingPhase::waiting && engine::is_take_length(bars)) {
        bars_ = bars;
        click(model);
    }
}

void HumSinger::stop(ViewModel& model)
{
    if (active()) {
        model.set_click_bars(0, 0);
    }
    phase_ = SingPhase::idle;
    buffer_.reset();
    for (auto& d : data_) {
        d = {};
    }
    wave_.clear();
    wave_frames_ = 0;
    peak_ = 0.0f;
}

void HumSinger::cancel(ViewModel& model)
{
    stop(model);
    failure_.reset();
}

void HumSinger::fail(ViewModel& model, SingProblem problem)
{
    stop(model);
    failure_ = std::move(problem);
}

bool HumSinger::copy(std::int64_t to)
{
    if (to <= next_) {
        return true;
    }
    const auto add = [this](std::size_t frames) { // silence, then what the buffer has
        for (std::uint32_t c = 0; c < buffer_->channels(); ++c) {
            data_[c].resize(data_[c].size() + frames, 0.0f);
        }
    };
    if (next_ < 0) { // the track began to listen after bar 1
        add(static_cast<std::size_t>(std::min<std::int64_t>(to, 0) - next_));
        next_ = std::min<std::int64_t>(to, 0);
    }
    const auto frames = static_cast<std::size_t>(to - next_);
    const std::size_t at = data_[0].size();
    add(frames);
    float* out[2] = {data_[0].data() + at, buffer_->channels() == 2 ? data_[1].data() + at : nullptr};
    if (frames > 0 && !buffer_->read(next_, frames, out)) {
        return false; // overwritten: the app stood still for 30 s
    }
    next_ = to;
    const auto per = std::max<std::int64_t>(1, std::llround(buffer_->sample_rate() / SingView::wave_per_second));
    for (const auto total = static_cast<std::int64_t>(data_[0].size()); wave_frames_ < total; ++wave_frames_) {
        if (wave_frames_ % per == 0) {
            wave_.push_back(0.0f);
        }
        const auto i = static_cast<std::size_t>(wave_frames_);
        float v = std::abs(data_[0][i]);
        if (buffer_->channels() == 2) {
            v = std::max(v, std::abs(data_[1][i]));
        }
        wave_.back() = std::max(wave_.back(), v);
        peak_ = std::max(peak_, v);
    }
    return true;
}

std::optional<HumSource> HumSinger::update(ViewModel& model)
{
    if (!active()) {
        return std::nullopt;
    }
    const auto& state = model.state();
    const auto& t = state.transport;
    // Another device, the device gone, or the track's source changed: a new
    // buffer, or none.
    if (state.input_channels <= 0 || source_lost(source_, state.input_channels) ||
        model.track_listens(track_).buffer != buffer_) {
        fail(model, stopped_problem());
        return std::nullopt;
    }
    if (phase_ == SingPhase::waiting) {
        if (buffer_->written() == 0) {
            return std::nullopt; // the track has just begun to listen
        }
        const auto* one = t.bar_line(start_bar_);
        if (one == nullptr) {
            if (t.bar > start_bar_) { // the app stood still past it
                fail(model, stopped_problem());
            }
            return std::nullopt;
        }
        start_ = one->at;
        next_ = start_ + latency_ - buffer_->start_time();
        phase_ = SingPhase::recording;
    }
    const std::uint32_t end_bar = start_bar_ + bars_;
    const auto* last = t.bar_line(end_bar);
    const std::int64_t written = buffer_->written();
    const std::int64_t end = last != nullptr ? last->at + latency_ - buffer_->start_time() : written;
    if ((last == nullptr && t.bar > end_bar) || !copy(std::min(written, end))) {
        fail(model, stopped_problem());
        return std::nullopt;
    }
    if (last == nullptr || next_ < end) {
        return std::nullopt;
    }
    // All of it is here (more was copied when the last bar line's event came late).
    const auto frames = static_cast<std::size_t>(std::max<std::int64_t>(0, last->at - start_));
    for (auto& d : data_) {
        d.resize(std::min(d.size(), frames));
    }
    if (!(peak_ >= silent_peak) || frames == 0) {
        fail(model, silent_problem(source_text(source_)));
        return std::nullopt;
    }
    std::uint32_t beats = 0;
    for (std::uint32_t b = start_bar_; b < end_bar; ++b) {
        const auto* line = t.bar_line(b); // the last 16 are there, so all 8
        beats += line != nullptr ? line->beats : std::max(1u, t.beats_per_bar);
    }
    const double rate = buffer_->sample_rate();
    HumSource s;
    s.from = HumFrom::sing;
    s.sound = buffer_->channels() == 2 ? engine::Sample::make_stereo(rate, data_[0], data_[1])
                                       : engine::Sample::make_mono(rate, data_[0]);
    s.end = s.sound->frames();
    s.name = "HUM";
    s.beats = beats;
    s.tempo_bpm = static_cast<double>(beats) * 60.0 * rate / static_cast<double>(frames);
    cancel(model);
    return s;
}

SingView HumSinger::view(const ViewModel& model, std::uint32_t bars, const std::string& label) const
{
    const auto& state = model.state();
    const auto& t = state.transport;
    SingView v;
    v.phase = phase_;
    v.playing = t.playing;
    v.bars = active() ? bars_ : bars;
    v.beats_per_bar = std::max(1u, t.beats_per_bar);
    const auto track = active() ? std::optional(track_) : sing_track(state, state.selected);
    if (track) {
        const auto& in = state.tracks[*track];
        v.input = source_text(in.source);
        v.level = std::max(in.source_peak[0], in.source_peak[1]);
    }
    if (!active()) {
        v.problem = sing_problem(state, label);
        if (!v.problem) {
            v.problem = failure_;
        }
    } else if (phase_ == SingPhase::waiting) {
        v.beats_left = t.bar >= start_bar_ ? 0u : (start_bar_ - t.bar) * v.beats_per_bar - std::min(t.beat, v.beats_per_bar);
    } else {
        const std::uint32_t end_bar = start_bar_ + bars_;
        v.bars_left = t.bar >= end_bar ? 0u : std::min(end_bar - t.bar, bars_);
        v.wave = wave_;
        // As long as the bars past were and the bars to come will be.
        const double rate = buffer_->sample_rate();
        const double tempo = t.grid_tempo_bpm > 0.0f ? static_cast<double>(t.grid_tempo_bpm) : 120.0;
        const auto* line = t.bar_line(t.bar);
        const double past = line != nullptr ? static_cast<double>(line->at - start_) : 0.0;
        const double length = past + v.bars_left * v.beats_per_bar * 60.0 / tempo * rate;
        v.progress = length > 0.0 ? std::clamp(static_cast<double>(data_[0].size()) / length, 0.0, 1.0) : 0.0;
    }
    return v;
}

// ---------------------------------------------------------------------------
// The words

std::string sing_status_text(const SingView& v)
{
    switch (v.phase) {
    case SingPhase::idle: break;
    case SingPhase::waiting: return !v.playing && v.beats_left <= v.beats_per_bar ? "COUNT-IN" : "WAITING FOR THE BEAT";
    case SingPhase::recording: return "RECORDING";
    }
    return {};
}

std::string sing_left_text(const SingView& v)
{
    if (v.phase != SingPhase::recording || v.bars_left == 0) {
        return {};
    }
    return v.bars_left == 1 ? "LAST BAR" : bars_word(v.bars_left) + " LEFT";
}

std::array<std::string, 2> sing_invitation(const SingView& v)
{
    const std::string are = bars_word(v.bars) + (v.bars == 1 ? " IS " : " ARE ");
    return {v.playing ? "TAP SING: " + are + "RECORDED FROM THE NEXT BAR LINE."
                      : "TAP SING: ONE BAR OF CLICKS, THEN " + are + "RECORDED.",
            "ONE VOICE, ONE NOTE AT A TIME, CLOSE TO THE MICROPHONE."};
}

std::string sing_from_note(const SingView& v)
{
    return (v.input.empty() ? std::string{} : v.input + ". ") +
           "WEAR HEADPHONES: THE MICROPHONE HEARS THE SPEAKERS TOO";
}

// ---------------------------------------------------------------------------
// The demo

std::optional<SingPhase> hum_demo_phase(const HumDemo& demo) noexcept
{
    switch (demo.state) {
    case HumDemo::State::ready: return SingPhase::idle;
    case HumDemo::State::waiting: return SingPhase::waiting;
    case HumDemo::State::recording: return SingPhase::recording;
    default: return std::nullopt;
    }
}

SingView demo_sing_view(SingPhase phase)
{
    SingView v;
    v.input = "IN 1-2";
    v.level = 0.3f;
    v.phase = phase;
    v.beats_left = 3;
    if (phase == SingPhase::recording) {
        v.bars_left = 2;
        v.progress = 0.64;
        // 4 bars at 120, as sung so far: a syllable every beat.
        for (int i = 0; i < 512; ++i) {
            const double in = std::fmod(i / 50.0, 1.0);
            const double note = 0.35 + 0.15 * std::sin(i / 50.0 * 2.3);
            v.wave.push_back(static_cast<float>(in < 0.8 ? note * std::sin(std::numbers::pi * std::sqrt(in / 0.8)) + 0.01 : 0.01));
        }
    }
    return v;
}

} // namespace pun::ui
