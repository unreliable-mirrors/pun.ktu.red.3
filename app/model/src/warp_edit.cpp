// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/warp_edit.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace pun::ui {

namespace {

using engine::SoundSlot;
using engine::WarpMarker;
using engine::WarpRefusal;

bool inside_rect(const Rect& r, double x, double y) noexcept
{
    return x >= r.x && x < r.right() && y >= r.y && y < r.bottom();
}

std::uint32_t per_bar(std::uint32_t beats_per_bar) noexcept
{
    return beats_per_bar > 0 ? beats_per_bar : 4;
}

void sort_by_source(WarpList& m)
{
    std::stable_sort(m.begin(), m.end(), [](const WarpMarker& a, const WarpMarker& b) { return a.source < b.source; });
}

// The map's points: (S, 0), the pins, (E, beats).
struct MapPoint {
    double frame = 0.0;
    double beat = 0.0;
};

std::vector<MapPoint> map_points(const ShapeSound& s, std::span<const WarpMarker> pins, double beats)
{
    std::vector<MapPoint> p;
    p.reserve(pins.size() + 2);
    p.push_back({static_cast<double>(s.start), 0.0});
    for (const auto& m : pins) {
        p.push_back({static_cast<double>(m.source), m.beat});
    }
    p.push_back({static_cast<double>(s.end), beats});
    return p;
}

// Linear through two points, by x (a flat piece: its first y).
double lerp(double x0, double y0, double x1, double y1, double x) noexcept
{
    if (!(x1 != x0)) {
        return y0;
    }
    return y0 + (x - x0) * (y1 - y0) / (x1 - x0);
}

// The edit `after` of `before` (marker `index` of `after` the one edited):
// its refusal, or one a marker in use before would get by it.
WarpRefusal edit_refusal(const ShapeSound& s, std::span<const WarpMarker> before, std::span<const WarpMarker> after,
                         std::size_t index)
{
    const auto why_after = warp_refusals(s, after);
    if (index < why_after.size() && why_after[index] != WarpRefusal::none) {
        return why_after[index];
    }
    const auto why_before = warp_refusals(s, before);
    // Match each marker of `before` with its place in `after`: the same
    // marker, by position (an add shifts the later ones by one).
    for (std::size_t j = 0; j < before.size(); ++j) {
        if (why_before[j] != WarpRefusal::none) {
            continue;
        }
        std::size_t k = j;
        if (after.size() > before.size() && j >= index) {
            k = j + 1; // an add at `index`
        }
        if (k < why_after.size() && k != index && why_after[k] != WarpRefusal::none) {
            return why_after[k];
        }
    }
    return WarpRefusal::none;
}

} // namespace

WarpList warp_of(const engine::SamplerZone& zone, SoundSlot slot)
{
    const auto snd = engine::sound_of(zone, slot);
    const auto m = snd.shape.warp.markers();
    return {m.begin(), m.end()};
}

engine::SamplerZone with_warp_markers(const engine::SamplerZone& zone, SoundSlot slot, std::span<const WarpMarker> markers)
{
    engine::SamplerZone z = zone;
    engine::SamplerSound snd = engine::sound_of(z, slot);
    if (snd.osc.on() || snd.source == nullptr) {
        return z;
    }
    WarpList m(markers.begin(), markers.end());
    sort_by_source(m);
    snd.shape.warp.set_markers(m);
    engine::set_sound(z, slot, snd);
    return z;
}

bool sound_warpable(const engine::SamplerZone& zone, SoundSlot slot) noexcept
{
    const auto& osc = slot == SoundSlot::b ? zone.b.osc : zone.osc;
    const auto& source = slot == SoundSlot::b ? zone.b.source : zone.source;
    const auto& shape = slot == SoundSlot::b ? zone.b.shape : zone.shape;
    return !osc.on() && source != nullptr && shape.mode == engine::TimeMode::bars && shape.keep_pitch;
}

std::string warp_unavailable(const engine::SamplerZone& zone, SoundSlot slot)
{
    const auto& osc = slot == SoundSlot::b ? zone.b.osc : zone.osc;
    const auto& source = slot == SoundSlot::b ? zone.b.source : zone.source;
    const auto& sample = slot == SoundSlot::b ? zone.b.sample : zone.sample;
    const auto& shape = slot == SoundSlot::b ? zone.b.shape : zone.shape;
    if (osc.on()) {
        return "OSC";
    }
    if (source == nullptr) {
        return sample == nullptr ? "NO SOUND" : "NO SOURCE";
    }
    if (shape.mode != engine::TimeMode::bars) {
        return "NOT BARS";
    }
    if (!shape.keep_pitch) {
        return "KEEP OFF";
    }
    return {};
}

// ---------------------------------------------------------------------------
// The map and the grid

double warp_beats_of(const ShapeSound& sound) noexcept
{
    return sound.shapeable && sound.readout.beats > 0.0 && std::isfinite(sound.readout.beats) ? sound.readout.beats
                                                                                              : 0.0;
}

WarpList warp_kept(const ShapeSound& sound, std::span<const WarpMarker> markers)
{
    if (!sound.shapeable || sound.wave == nullptr || markers.empty()) {
        return {};
    }
    return engine::tidy_warp(markers, *sound.wave, sound.shape).kept;
}

std::vector<WarpRefusal> warp_refusals(const ShapeSound& sound, std::span<const WarpMarker> markers)
{
    std::vector<WarpRefusal> why(markers.size(), WarpRefusal::none);
    if (markers.empty()) {
        return why;
    }
    if (!sound.shapeable || sound.wave == nullptr) {
        std::fill(why.begin(), why.end(), WarpRefusal::outside_trim);
        return why;
    }
    for (const auto& r : engine::tidy_warp(markers, *sound.wave, sound.shape).refused) {
        if (r.index < why.size()) {
            why[r.index] = r.why;
        }
    }
    return why;
}

double warp_beat_at(const ShapeSound& sound, std::span<const WarpMarker> pins, double frame) noexcept
{
    const double beats = warp_beats_of(sound);
    if (!(beats > 0.0) || sound.end <= sound.start || !std::isfinite(frame)) {
        return 0.0;
    }
    // (S, 0), the pins, (E, beats): no allocation, a walk.
    double x0 = static_cast<double>(sound.start);
    double y0 = 0.0;
    for (std::size_t k = 0; k <= pins.size(); ++k) {
        const double x1 = k < pins.size() ? static_cast<double>(pins[k].source) : static_cast<double>(sound.end);
        const double y1 = k < pins.size() ? pins[k].beat : beats;
        if (frame <= x1 || k == pins.size()) {
            return lerp(x0, y0, x1, y1, frame);
        }
        x0 = x1;
        y0 = y1;
    }
    return 0.0;
}

double warp_frame_at(const ShapeSound& sound, std::span<const WarpMarker> pins, double beat) noexcept
{
    const double beats = warp_beats_of(sound);
    if (!(beats > 0.0) || sound.end <= sound.start || !std::isfinite(beat)) {
        return static_cast<double>(sound.start);
    }
    double x0 = static_cast<double>(sound.start);
    double y0 = 0.0;
    for (std::size_t k = 0; k <= pins.size(); ++k) {
        const double x1 = k < pins.size() ? static_cast<double>(pins[k].source) : static_cast<double>(sound.end);
        const double y1 = k < pins.size() ? pins[k].beat : beats;
        if (beat <= y1 || k == pins.size()) {
            return lerp(y0, x0, y1, x1, beat);
        }
        x0 = x1;
        y0 = y1;
    }
    return static_cast<double>(sound.end);
}

std::vector<GridLine> warp_grid_lines(const ShapeSound& sound, const WaveView& view, double width_px, double min_px)
{
    std::vector<GridLine> out;
    const double beats = warp_beats_of(sound);
    if (!(beats > 0.0) || !view.valid() || !(width_px > 0.0) || sound.end <= sound.start) {
        return out;
    }
    const auto pins = sound.readout.warp.markers();
    const auto total = static_cast<std::int64_t>(std::floor(beats / warp_snap_beats + 1e-9));
    const double step = static_cast<double>(sound.end - sound.start) / (beats / warp_snap_beats); // a 1/16, on average
    const double px = width_px / view.span();
    const auto bar16 = static_cast<std::int64_t>(4 * per_bar(sound.beats_per_bar));
    std::int64_t stride = 1;
    if (step * px < min_px) {
        stride = 4;
    }
    if (static_cast<double>(stride) * step * px < min_px) {
        stride = bar16;
        while (static_cast<double>(stride) * step * px < min_px && stride < (std::int64_t{1} << 40)) {
            stride *= 2;
        }
    }
    out.reserve(256);
    for (std::int64_t n = stride; n < total && out.size() < 1024; n += stride) {
        const double f = warp_frame_at(sound, pins, static_cast<double>(n) * warp_snap_beats);
        if (!in_view(view, f)) {
            continue;
        }
        GridLine line;
        line.frame = f;
        line.level = n % bar16 == 0 ? GridLine::Level::bar
                     : n % 4 == 0   ? GridLine::Level::beat
                                    : GridLine::Level::sixteenth;
        out.push_back(line);
    }
    return out;
}

double snap_warp_beat(double beat) noexcept
{
    if (!std::isfinite(beat)) {
        return beat;
    }
    return std::round(beat / warp_snap_beats) * warp_snap_beats;
}

std::string warp_beat_text(double beat, std::uint32_t beats_per_bar)
{
    if (!std::isfinite(beat)) {
        return "?";
    }
    const auto bpb = static_cast<std::int64_t>(per_bar(beats_per_bar));
    const double sixteenths = std::max(0.0, beat) / warp_snap_beats;
    const auto q = static_cast<std::int64_t>(std::llround(sixteenths));
    const bool off = std::abs(sixteenths - static_cast<double>(q)) > 1e-6;
    const std::int64_t bar = q / (4 * bpb) + 1;
    const std::int64_t in_bar = (q % (4 * bpb)) / 4 + 1;
    const std::int64_t six = q % 4 + 1;
    std::string out = off ? "~" : "";
    out += std::to_string(bar) + "." + std::to_string(in_bar);
    if (six != 1) {
        out += "." + std::to_string(six);
    }
    return out;
}

// ---------------------------------------------------------------------------
// The markers on the wave

int warp_tab_rows(const WaveStripLayout& strip, const WaveView& view, std::span<const WarpMarker> markers) noexcept
{
    double last = -1e30;
    for (const auto& m : markers) {
        const auto f = static_cast<double>(m.source);
        if (!in_view(view, f)) {
            continue;
        }
        const double x = frame_x(strip.wave, view, f);
        if (x - last < static_cast<double>(warp_tab::w + 2)) {
            return 2;
        }
        last = x;
    }
    return 1;
}

Rect warp_tab_rect(const WaveStripLayout& strip, const WaveView& view, double frame, std::size_t index, int rows,
                   const Rect& bounds) noexcept
{
    const int w = warp_tab::w;
    const int row_h = rows > 1 ? strip.bottom_tabs.h / 2 : strip.bottom_tabs.h;
    const int cx = static_cast<int>(std::lround(std::clamp(frame_x(strip.wave, view, frame), -1e6, 1e6)));
    const int x = std::clamp(cx - w / 2, bounds.x, std::max(bounds.x, bounds.right() - w));
    const int row = rows > 1 ? static_cast<int>(index % 2) : 0;
    return {x, strip.bottom_tabs.y + row * row_h, w, row_h};
}

int hit_warp_marker(const WaveStripLayout& strip, const ShapeSound& sound, int x, int y, const Rect& bounds) noexcept
{
    if (!sound.warp_edit || !sound.has_wave() || sound.warp.empty()) {
        return -1;
    }
    const auto view = view_of(sound);
    const auto& m = sound.warp;
    if (inside_rect(strip.bottom_tabs, x, y)) {
        const int rows = warp_tab_rows(strip, view, m);
        for (std::size_t k = m.size(); k-- > 0;) {
            const auto f = static_cast<double>(m[k].source);
            if (in_view(view, f) && inside_rect(warp_tab_rect(strip, view, f, k, rows, bounds), x, y)) {
                return static_cast<int>(k);
            }
        }
        return -1;
    }
    if (!inside_rect(strip.wave, x, y)) {
        return -1;
    }
    int best = -1;
    double best_d = static_cast<double>(warp_tab::line_grab) + 0.5;
    for (std::size_t k = 0; k < m.size(); ++k) {
        const auto f = static_cast<double>(m[k].source);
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

bool warp_dragged_off(const WaveStripLayout& strip, double y) noexcept
{
    return y < static_cast<double>(strip.wave.y - warp_tab::off_margin) ||
           y > static_cast<double>(strip.bottom_tabs.bottom() + warp_tab::off_margin);
}

double warp_drag_beat(const ShapeSound& sound, std::span<const WarpMarker> base, std::size_t index, double grab_frame,
                      double frame, bool free)
{
    if (index >= base.size()) {
        return 0.0;
    }
    WarpList others(base.begin(), base.end());
    others.erase(others.begin() + static_cast<std::ptrdiff_t>(index));
    const auto pins = warp_kept(sound, others);
    const double delta = warp_beat_at(sound, pins, frame) - warp_beat_at(sound, pins, grab_frame);
    const double beat = base[index].beat + delta;
    return free ? beat : snap_warp_beat(beat);
}

WarpEdit moved_warp(const ShapeSound& sound, std::span<const WarpMarker> base, std::size_t index, double beat)
{
    WarpEdit e;
    e.markers.assign(base.begin(), base.end());
    e.index = index;
    if (index >= base.size()) {
        return e;
    }
    WarpList m = e.markers;
    m[index].beat = beat;
    e.refused = edit_refusal(sound, base, m, index);
    if (e.ok()) {
        e.markers = std::move(m);
    }
    return e;
}

WarpList without_warp(std::span<const WarpMarker> base, std::size_t index)
{
    WarpList m(base.begin(), base.end());
    if (index < m.size()) {
        m.erase(m.begin() + static_cast<std::ptrdiff_t>(index));
    }
    return m;
}

WarpEdit with_warp(const ShapeSound& sound, std::span<const WarpMarker> base, double frame, bool free)
{
    WarpEdit e;
    e.markers.assign(base.begin(), base.end());
    if (!std::isfinite(frame) || !(frame > static_cast<double>(sound.start)) || !(frame < static_cast<double>(sound.end))) {
        e.refused = WarpRefusal::outside_trim;
        return e;
    }
    if (base.size() >= engine::WarpMarkers::capacity) {
        e.refused = WarpRefusal::too_many;
        return e;
    }
    const auto pins = warp_kept(sound, base);
    const double at = warp_beat_at(sound, pins, frame);
    WarpMarker add{static_cast<std::int64_t>(std::llround(frame)), free ? at : snap_warp_beat(at)};
    WarpList m = e.markers;
    sort_by_source(m);
    const auto it =
        std::upper_bound(m.begin(), m.end(), add, [](const WarpMarker& a, const WarpMarker& b) { return a.source < b.source; });
    e.index = static_cast<std::size_t>(it - m.begin());
    WarpList sorted_base = m;
    m.insert(it, add);
    e.refused = edit_refusal(sound, sorted_base, m, e.index);
    if (e.ok()) {
        e.markers = std::move(m);
    }
    return e;
}

std::string warp_idle_text(const ShapeSound& sound, bool is_b)
{
    std::string out = is_b ? "B WARP  " : "WARP  ";
    const std::size_t n = sound.warp.size();
    if (n == 0) {
        return out + "NO MARKERS: DOUBLE-TAP TO ADD, OR AUTO WARP";
    }
    const auto why = warp_refusals(sound, sound.warp);
    const auto unused = static_cast<std::size_t>(
        std::count_if(why.begin(), why.end(), [](WarpRefusal w) { return w != WarpRefusal::none; }));
    out += std::to_string(n) + (n == 1 ? " MARKER" : " MARKERS");
    if (unused > 0) {
        out += ", " + std::to_string(unused) + " UNUSED";
    }
    return out + "  \xc2\xb7  LOOP AND SLICE MARKERS LOCKED IN WARP";
}

std::string warp_drag_text(const ShapeSound& sound, std::size_t index, double beat, WarpRefusal refused, bool off,
                           bool is_b)
{
    std::string out = is_b ? "B " : "";
    out += "WARP " + std::to_string(index + 1) + "  ";
    if (off) {
        return out + "OFF THE WAVE: LET GO TO DELETE";
    }
    const std::string at = warp_beat_text(beat, sound.beats_per_bar);
    if (refused != WarpRefusal::none) {
        return out + at + "  REFUSED: " + engine::warp_refusal_name(refused);
    }
    std::string from;
    if (index < sound.warp.size()) {
        from = "  FROM " + time_text(static_cast<double>(sound.warp[index].source) /
                                     (sound.rate > 0.0 ? sound.rate : 48000.0));
    }
    return out + "BEAT " + at + from;
}

std::string warp_refused_text(WarpRefusal why)
{
    return std::string("WARP MARKER REFUSED: ") + engine::warp_refusal_name(why);
}

std::string warp_count_text(const ShapeSound& sound, bool busy)
{
    std::string out = busy ? "AUTO WARP\xe2\x80\xa6\n" : "";
    const std::size_t n = sound.warp.size();
    if (n == 0) {
        return out + "NO MARKERS" + (busy ? "" : "\nDOUBLE-TAP ADDS");
    }
    const auto why = warp_refusals(sound, sound.warp);
    const auto unused = static_cast<std::size_t>(
        std::count_if(why.begin(), why.end(), [](WarpRefusal w) { return w != WarpRefusal::none; }));
    out += std::to_string(n) + (n == 1 ? " MARKER" : " MARKERS");
    if (!busy) {
        out += unused > 0 ? "\n" + std::to_string(unused) + " UNUSED" : std::string("\nALL IN USE");
    }
    return out;
}

// ---------------------------------------------------------------------------
// AUTO WARP

std::optional<WarpJob> warp_job_for(const engine::SamplerZone& zone, std::size_t track, SoundSlot slot,
                                    double sensitivity)
{
    if (!sound_warpable(zone, slot)) {
        return std::nullopt;
    }
    const auto snd = engine::sound_of(zone, slot);
    const auto r = engine::read_shape(*snd.source, snd.shape);
    if (r.end <= r.start) {
        return std::nullopt;
    }
    WarpJob job;
    job.track = track;
    job.slot = slot;
    job.source = snd.source;
    job.shape = snd.shape;
    job.settings.sensitivity = std::isfinite(sensitivity) ? std::clamp(sensitivity, 0.0, 1.0) : 0.5;
    return job;
}

bool warp_result_fits(const WarpJobResult& result, const engine::SamplerZone& zone) noexcept
{
    const SoundSlot slot = result.job.slot;
    if (!sound_warpable(zone, slot)) {
        return false;
    }
    const auto& source = slot == SoundSlot::b ? zone.b.source : zone.source;
    const auto& shape = slot == SoundSlot::b ? zone.b.shape : zone.shape;
    const auto& was = result.job.shape;
    return source == result.job.source && shape.start == was.start && shape.end == was.end && shape.bars == was.bars &&
           shape.beats_per_bar == was.beats_per_bar;
}

std::string auto_warp_text(const engine::AutoWarpResult& result)
{
    if (result.hits == 0) {
        return "AUTO WARP: NO HITS";
    }
    const std::size_t n = result.markers.size();
    std::string out = "AUTO WARP: " + std::to_string(n) + (n == 1 ? " MARKER" : " MARKERS") + " \xc2\xb7 " +
                      std::to_string(result.hits) + (result.hits == 1 ? " HIT" : " HITS");
    if (result.dropped > 0) {
        out += ", " + std::to_string(result.dropped) + " DROPPED";
    }
    return out;
}

WarpDetector::~WarpDetector()
{
    if (future_.valid()) {
        future_.wait();
    }
}

bool WarpDetector::start(WarpJob job)
{
    if (busy() || job.source == nullptr) {
        return false;
    }
    future_ = std::async(std::launch::async, [job = std::move(job)]() mutable {
        const auto t0 = std::chrono::steady_clock::now();
        WarpJobResult r;
        r.result = engine::auto_warp(*job.source, job.shape, job.settings);
        r.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        r.job = std::move(job);
        return r;
    });
    return true;
}

std::optional<WarpJobResult> WarpDetector::poll()
{
    if (!future_.valid() || future_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return std::nullopt;
    }
    return future_.get();
}

bool WarpDetector::wait(std::chrono::milliseconds timeout) const
{
    return !future_.valid() || future_.wait_for(timeout) == std::future_status::ready;
}

// ---------------------------------------------------------------------------
// UNDO

void WarpHistory::push(std::size_t track, SoundSlot slot, std::span<const WarpMarker> before)
{
    entries_.push_back({track, slot, WarpList(before.begin(), before.end())});
    while (entries_.size() > capacity) {
        entries_.pop_front();
    }
}

bool WarpHistory::can_undo(std::size_t track, SoundSlot slot) const noexcept
{
    return std::any_of(entries_.begin(), entries_.end(),
                       [&](const Entry& e) { return e.track == track && e.slot == slot; });
}

std::optional<WarpList> WarpHistory::undo(std::size_t track, SoundSlot slot)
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
