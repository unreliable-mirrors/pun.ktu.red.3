// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/slice_edit.hpp>

#include <pun/engine/sound_shape.hpp>
#include <pun/ui/note_name.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace pun::ui {

namespace {

using engine::SoundSlot;

bool inside_rect(const Rect& r, double x, double y) noexcept
{
    return x >= r.x && x < r.right() && y >= r.y && y < r.bottom();
}

std::int64_t clamp_inside(const ShapeSound& s, double frame) noexcept
{
    if (!std::isfinite(frame)) {
        frame = static_cast<double>(s.start);
    }
    const auto lo = static_cast<double>(s.start + 1);
    const auto hi = static_cast<double>(std::max(s.start + 1, s.end - 1));
    return static_cast<std::int64_t>(std::llround(std::clamp(frame, lo, hi)));
}

} // namespace

const engine::SoundSlices& slices_of(const engine::SamplerZone& zone, SoundSlot slot) noexcept
{
    return slot == SoundSlot::b ? zone.b.slices : zone.slices;
}

engine::SoundSlices& slices_of(engine::SamplerZone& zone, SoundSlot slot) noexcept
{
    return slot == SoundSlot::b ? zone.b.slices : zone.slices;
}

bool sound_slicing(const engine::SamplerZone& zone, SoundSlot slot) noexcept
{
    const auto& osc = slot == SoundSlot::b ? zone.b.osc : zone.osc;
    return !osc.on() && engine::speech_of(zone, slot) == nullptr && slices_of(zone, slot).slicing();
}

std::string slice_key_name(std::size_t index)
{
    return note_name(static_cast<int>(engine::slice_base_key) + static_cast<int>(std::min<std::size_t>(index, 127)));
}

std::string slice_range_text(std::size_t count)
{
    if (count == 0) {
        return {};
    }
    if (count == 1) {
        return slice_key_name(0);
    }
    return slice_key_name(0) + " - " + slice_key_name(count - 1);
}

std::vector<std::int64_t> tidy_markers(const ShapeSound& sound, std::vector<std::int64_t> markers)
{
    return engine::tidy_slices(std::move(markers), sound.rate, sound.start, sound.end);
}

std::vector<std::int64_t> moved_marker(const ShapeSound& sound, std::span<const std::int64_t> base, std::size_t index,
                                       double frame)
{
    std::vector<std::int64_t> m(base.begin(), base.end());
    if (index > 0 && index < m.size()) {
        m[index] = clamp_inside(sound, frame);
    }
    return tidy_markers(sound, std::move(m));
}

std::vector<std::int64_t> without_marker(const ShapeSound& sound, std::span<const std::int64_t> base, std::size_t index)
{
    std::vector<std::int64_t> m(base.begin(), base.end());
    if (index > 0 && index < m.size()) {
        m.erase(m.begin() + static_cast<std::ptrdiff_t>(index));
    }
    return tidy_markers(sound, std::move(m));
}

std::vector<std::int64_t> with_marker(const ShapeSound& sound, std::span<const std::int64_t> base, double frame)
{
    std::vector<std::int64_t> m(base.begin(), base.end());
    if (std::isfinite(frame) && frame > static_cast<double>(sound.start) && frame < static_cast<double>(sound.end)) {
        m.push_back(static_cast<std::int64_t>(std::llround(frame)));
    }
    return tidy_markers(sound, std::move(m));
}

std::vector<std::int64_t> retidy_markers(const ShapeSound& sound, std::span<const std::int64_t> base)
{
    std::vector<std::int64_t> m;
    if (base.size() > 1) {
        m.assign(base.begin() + 1, base.end());
    }
    return tidy_markers(sound, std::move(m));
}

engine::SamplerZone with_markers(const engine::SamplerZone& zone, SoundSlot slot, std::span<const std::int64_t> markers)
{
    engine::SamplerZone z = zone;
    slices_of(z, slot).set_markers(markers);
    return z;
}

engine::SamplerZone with_play(const engine::SamplerZone& zone, SoundSlot slot, engine::PlayMode play)
{
    engine::SamplerZone z = zone;
    const ShapeSound s = shape_sound(zone, slot);
    if (!s.has_wave() || s.is_osc()) {
        return z;
    }
    auto& sl = slices_of(z, slot);
    sl.play = play;
    if (play == engine::PlayMode::slices && sl.count == 0) {
        const auto m = tidy_markers(s, {});
        sl.set_markers(m);
    }
    return z;
}

// ---------------------------------------------------------------------------
// The markers on the wave

int slice_tab_rows(const WaveStripLayout& strip, const WaveView& view, std::span<const std::int64_t> markers) noexcept
{
    double last = -1e30;
    for (const auto m : markers) {
        const double f = static_cast<double>(m);
        if (!in_view(view, f)) {
            continue;
        }
        const double x = frame_x(strip.wave, view, f);
        if (x - last < static_cast<double>(slice_tab::w + 2)) {
            return 2;
        }
        last = x;
    }
    return 1;
}

Rect slice_tab_rect(const WaveStripLayout& strip, const WaveView& view, double frame, std::size_t index, int rows,
                    const Rect& bounds) noexcept
{
    const int w = slice_tab::w;
    const int row_h = rows > 1 ? strip.bottom_tabs.h / 2 : strip.bottom_tabs.h;
    const int cx = static_cast<int>(std::lround(std::clamp(frame_x(strip.wave, view, frame), -1e6, 1e6)));
    const int x = std::clamp(cx - w / 2, bounds.x, std::max(bounds.x, bounds.right() - w));
    const int row = rows > 1 ? static_cast<int>(index % 2) : 0;
    return {x, strip.bottom_tabs.y + row * row_h, w, row_h};
}

int hit_slice_marker(const WaveStripLayout& strip, const ShapeSound& sound, int x, int y, const Rect& bounds) noexcept
{
    if (!sound.slicing || sound.warp_edit || !sound.has_wave() || sound.markers.size() < 2) { // issue #191
        return -1;
    }
    const auto view = view_of(sound);
    const auto& m = sound.markers;
    if (inside_rect(strip.bottom_tabs, x, y)) {
        const int rows = slice_tab_rows(strip, view, m);
        for (std::size_t k = m.size(); k-- > 0;) {
            const auto f = static_cast<double>(m[k]);
            if (in_view(view, f) && inside_rect(slice_tab_rect(strip, view, f, k, rows, bounds), x, y)) {
                return k == 0 ? -1 : static_cast<int>(k);
            }
        }
        return -1;
    }
    if (!inside_rect(strip.wave, x, y)) {
        return -1;
    }
    int best = -1;
    double best_d = static_cast<double>(slice_tab::line_grab) + 0.5;
    for (std::size_t k = 1; k < m.size(); ++k) {
        const auto f = static_cast<double>(m[k]);
        if (!in_view(view, f)) {
            continue;
        }
        const double d = std::abs(frame_x(strip.wave, view, f) - static_cast<double>(x));
        if (d < best_d) {
            best_d = d;
            best = static_cast<int>(k);
        }
    }
    return best;
}

bool slice_dragged_off(const WaveStripLayout& strip, double y) noexcept
{
    return y < static_cast<double>(strip.wave.y - slice_tab::off_margin) ||
           y > static_cast<double>(strip.bottom_tabs.bottom() + slice_tab::off_margin);
}

std::optional<std::size_t> playing_slice(const Playhead& head, std::size_t count) noexcept
{
    if (head.note < engine::slice_base_key) {
        return std::nullopt;
    }
    const std::size_t i = head.note - engine::slice_base_key;
    return i < count ? std::optional<std::size_t>(i) : std::nullopt;
}

std::array<std::int64_t, 2> slice_span(const ShapeSound& sound, std::size_t index) noexcept
{
    const auto& m = sound.markers;
    if (index >= m.size()) {
        return {sound.end, sound.end};
    }
    const std::int64_t from = std::clamp(m[index], sound.start, sound.end);
    const std::int64_t to = index + 1 < m.size() ? std::clamp(m[index + 1], from, sound.end) : sound.end;
    return {from, to};
}

std::string slice_drag_text(const ShapeSound& sound, std::size_t index, double frame, bool off, bool is_b)
{
    std::string out = is_b ? "B " : "";
    out += "SLICE " + std::to_string(index + 1) + "  " + slice_key_name(index) + "  ";
    if (off) {
        return out + "OFF THE WAVE: LET GO TO DELETE";
    }
    return out + time_text(frame / (sound.rate > 0.0 ? sound.rate : 48000.0));
}

// ---------------------------------------------------------------------------
// Detection

int slice_parts_index(std::uint32_t parts) noexcept
{
    int best = 0;
    std::uint32_t best_d = ~0u;
    for (std::size_t i = 0; i < slice_parts_choices.size(); ++i) {
        const std::uint32_t c = slice_parts_choices[i];
        const std::uint32_t d = c > parts ? c - parts : parts - c;
        if (d < best_d) {
            best_d = d;
            best = static_cast<int>(i);
        }
    }
    return best;
}

int slice_grid_index(engine::SliceGrid grid) noexcept
{
    for (std::size_t i = 0; i < slice_grid_choices.size(); ++i) {
        if (slice_grid_choices[i] == grid) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

engine::SliceSettings slice_settings_for(const engine::SamplerZone& zone, SoundSlot slot, engine::SliceSettings settings,
                                         double song_tempo_bpm)
{
    const engine::SamplerSound snd = engine::sound_of(zone, slot);
    const ShapeSound s = shape_sound(zone, slot);
    const double speed = s.shapeable && s.readout.speed > 0.0 ? s.readout.speed : 1.0;
    settings.speed = speed;
    settings.tempo_bpm =
        s.shapeable && snd.shape.mode == engine::TimeMode::bars ? snd.shape.tempo_bpm : song_tempo_bpm;
    return settings;
}

std::optional<SliceJob> slice_job_for(const engine::SamplerZone& zone, std::size_t track, SoundSlot slot,
                                      const engine::SliceSettings& settings, double song_tempo_bpm)
{
    const ShapeSound s = shape_sound(zone, slot);
    if (!s.has_wave() || s.is_osc() || s.end <= s.start) {
        return std::nullopt;
    }
    SliceJob job;
    job.track = track;
    job.slot = slot;
    job.sound = s.wave;
    job.start = s.start;
    job.end = s.end;
    job.settings = slice_settings_for(zone, slot, settings, song_tempo_bpm);
    return job;
}

bool slice_result_fits(const SliceJobResult& result, const engine::SamplerZone& zone) noexcept
{
    const ShapeSound s = shape_sound(zone, result.job.slot);
    return s.has_wave() && !s.is_osc() && s.wave == result.job.sound && s.start == result.job.start &&
           s.end == result.job.end;
}

SliceDetector::~SliceDetector()
{
    if (future_.valid()) {
        future_.wait();
    }
}

bool SliceDetector::start(SliceJob job)
{
    if (busy() || job.sound == nullptr) {
        return false;
    }
    future_ = std::async(std::launch::async, [job = std::move(job)]() mutable {
        const auto t0 = std::chrono::steady_clock::now();
        SliceJobResult r;
        r.markers = engine::detect_slices(*job.sound, job.start, job.end, job.settings);
        r.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        r.job = std::move(job);
        return r;
    });
    return true;
}

std::optional<SliceJobResult> SliceDetector::poll()
{
    if (!future_.valid() || future_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return std::nullopt;
    }
    return future_.get();
}

bool SliceDetector::wait(std::chrono::milliseconds timeout) const
{
    return !future_.valid() || future_.wait_for(timeout) == std::future_status::ready;
}

// ---------------------------------------------------------------------------
// SLICE TO CLIP

std::optional<engine::ClipContents> slice_clip(const engine::SamplerZone& zone, SoundSlot slot, double song_tempo_bpm,
                                                std::uint32_t beats_per_bar)
{
    if (!sound_slicing(zone, slot)) {
        return std::nullopt;
    }
    const ShapeSound s = shape_sound(zone, slot);
    const double speed = s.shapeable && s.readout.speed > 0.0 ? s.readout.speed : 1.0;
    if (!s.has_wave() || s.end <= s.start || s.markers.empty() || !(s.rate > 0.0) || !std::isfinite(speed) ||
        !(song_tempo_bpm > 0.0) || !std::isfinite(song_tempo_bpm)) {
        return std::nullopt;
    }
    // A source frame heard: its place in the shaped sound (shaped_frame: x
    // 1 / speed, or along the warp map, issue #190), a frame of it 1 / rate s;
    // without a render, 1 / (rate x speed) s from S. At the song's tempo,
    // tempo / 60 x 960 ticks a second.
    const double ticks_per_frame = song_tempo_bpm / 60.0 * static_cast<double>(engine::ticks_per_beat) / s.rate;
    const bool rendered = s.shapeable && s.readout.frames > 0;
    constexpr auto q = engine::ticks_per_step(engine::StepLength::sixteenth);
    constexpr double max_ticks = static_cast<double>(engine::ClipContents::max_beats * engine::ticks_per_beat);
    const auto at = [&](std::int64_t frame) -> engine::ClipTick {
        const auto f = static_cast<double>(std::clamp(frame, s.start, s.end));
        const double heard = rendered ? engine::shaped_frame(s.readout, f) - engine::shaped_frame(s.readout, static_cast<double>(s.start))
                                      : (f - static_cast<double>(s.start)) / speed;
        const double t = heard * ticks_per_frame;
        const double steps = std::round(std::clamp(t, 0.0, max_ticks) / static_cast<double>(q));
        return static_cast<engine::ClipTick>(steps) * q;
    };
    const engine::ClipTick end = std::max(at(s.end), q);
    engine::ClipContents c;
    c.step = engine::StepLength::sixteenth;
    // Whole bars of the set's meter (ADR 0323), a part bar rounded up.
    const std::uint32_t bar_beats = beats_per_bar == 0 ? engine::clip_beats_per_bar : beats_per_bar;
    const std::uint32_t beats = (end + engine::ticks_per_beat - 1) / engine::ticks_per_beat;
    c.beats = engine::clip_beats_for_bars(engine::bars_holding(beats, bar_beats), bar_beats);
    const std::size_t n = std::min(s.markers.size(), std::size_t{128} - engine::slice_base_key);
    std::vector<engine::ClipTick> starts(n);
    for (std::size_t k = 0; k < n; ++k) {
        starts[k] = at(s.markers[k]);
    }
    for (std::size_t k = 0; k < n; ++k) {
        engine::ClipTick next = end;
        for (std::size_t j = k + 1; j < n; ++j) {
            if (starts[j] > starts[k]) {
                next = std::min(next, starts[j]);
            }
        }
        engine::ClipNote note;
        note.pitch = static_cast<std::uint8_t>(engine::slice_base_key + k);
        note.start = starts[k];
        note.length = next > starts[k] ? next - starts[k] : q;
        note.velocity = 100;
        c.notes.push_back(note);
    }
    return engine::normalize(std::move(c));
}

std::string slice_to_clip_text(const engine::ClipContents& contents, std::uint32_t beats_per_bar)
{
    const std::size_t n = contents.notes.size();
    const std::uint32_t b = engine::bars_holding(contents.beats, beats_per_bar);
    return "SLICE TO CLIP: " + std::to_string(n) + (n == 1 ? " NOTE" : " NOTES") + " \xc2\xb7 " + std::to_string(b) +
           (b == 1 ? " BAR" : " BARS");
}

// ---------------------------------------------------------------------------
// UNDO

void SliceHistory::push(std::size_t track, SoundSlot slot, std::span<const std::int64_t> before)
{
    entries_.push_back({track, slot, std::vector<std::int64_t>(before.begin(), before.end())});
    while (entries_.size() > capacity) {
        entries_.pop_front();
    }
}

bool SliceHistory::can_undo(std::size_t track, SoundSlot slot) const noexcept
{
    return std::any_of(entries_.begin(), entries_.end(),
                       [&](const Entry& e) { return e.track == track && e.slot == slot; });
}

std::optional<std::vector<std::int64_t>> SliceHistory::undo(std::size_t track, SoundSlot slot)
{
    for (auto it = entries_.end(); it != entries_.begin();) {
        --it;
        if (it->track == track && it->slot == slot) {
            auto markers = std::move(it->markers);
            entries_.erase(it);
            return markers;
        }
    }
    return std::nullopt;
}

} // namespace pun::ui
