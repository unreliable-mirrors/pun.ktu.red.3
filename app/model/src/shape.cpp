// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/shape.hpp>

#include <pun/engine/loop.hpp>
#include <pun/engine/slice_detect.hpp>
#include <pun/engine/sound_shape.hpp>
#include <pun/ui/import_sound.hpp>
#include <pun/ui/note_name.hpp>
#include <pun/ui/shape_controls.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace pun::ui {

namespace {

constexpr double min_loop_frames = engine::LoopPoints::min_frames;

std::string fixed(double v, int decimals)
{
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.*f", decimals, v);
    return buf;
}

double now_ms_steady()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

bool inside(const Rect& r, int x, int y) noexcept
{
    return x >= r.x && x < r.right() && y >= r.y && y < r.bottom();
}

} // namespace

// ---------------------------------------------------------------------------
// The overview

std::int64_t overview_base(std::int64_t frames) noexcept
{
    std::int64_t base = 1;
    while (base < 16 && frames / (base * 2) >= 65536) {
        base *= 2;
    }
    return base;
}

engine::SoundChannels wave_channels(const engine::Sample& sound, engine::SoundChannels channels) noexcept
{
    return sound.channel_count() < 2 ? engine::SoundChannels::stereo : channels;
}

WaveOverview build_overview(const engine::Sample& sound, engine::SoundChannels which)
{
    WaveOverview o;
    o.frames = sound.frames();
    o.sample_rate = sound.sample_rate();
    o.base = overview_base(o.frames);
    if (o.frames <= 0) {
        return o;
    }
    const std::int64_t buckets = (o.frames + o.base - 1) / o.base;
    std::vector<Peak> level(static_cast<std::size_t>(buckets));
    which = wave_channels(sound, which);
    // Issue #295: the channels the voices read. STEREO folds every channel;
    // L or R reads that one; MONO the mean of the two.
    const float* first_channel = sound.channel(which == engine::SoundChannels::right ? 1 : 0);
    const float* sum = which == engine::SoundChannels::mono ? sound.channel(1) : nullptr;
    const std::uint32_t channels = which == engine::SoundChannels::stereo ? sound.channel_count() : 1;
    for (std::int64_t i = 0; i < buckets; ++i) {
        const std::int64_t from = i * o.base;
        const std::int64_t to = std::min(o.frames, from + o.base);
        float lo = 0.0f;
        float hi = 0.0f;
        bool first = true;
        for (std::uint32_t c = 0; c < channels; ++c) {
            const float* d = channels > 1 ? sound.channel(c) : first_channel;
            for (std::int64_t f = from; f < to; ++f) {
                const float v = sum != nullptr ? (d[f] + sum[f]) * 0.5f : d[f];
                if (first) {
                    lo = hi = v;
                    first = false;
                } else {
                    lo = std::min(lo, v);
                    hi = std::max(hi, v);
                }
            }
        }
        level[static_cast<std::size_t>(i)] = {lo, hi};
    }
    o.levels.push_back(std::move(level));
    while (o.levels.back().size() > 1) {
        const auto& below = o.levels.back();
        std::vector<Peak> up((below.size() + 1) / 2);
        for (std::size_t i = 0; i < up.size(); ++i) {
            const Peak& a = below[2 * i];
            const Peak& b = 2 * i + 1 < below.size() ? below[2 * i + 1] : a;
            up[i] = {std::min(a.lo, b.lo), std::max(a.hi, b.hi)};
        }
        o.levels.push_back(std::move(up));
    }
    return o;
}

std::vector<Peak> column_peaks(const WaveOverview& o, double from, double to, int columns)
{
    std::vector<Peak> out;
    if (columns <= 0 || o.levels.empty() || !(to > from)) {
        return out;
    }
    out.resize(static_cast<std::size_t>(columns));
    const double per = (to - from) / static_cast<double>(columns);
    // The coarsest level whose Peaks fit in a column.
    std::size_t level = 0;
    while (level + 1 < o.levels.size() && static_cast<double>(o.span(level + 1)) <= per) {
        ++level;
    }
    const auto& peaks = o.levels[level];
    const double span = static_cast<double>(o.span(level));
    const auto last = static_cast<std::int64_t>(peaks.size()) - 1;
    for (int x = 0; x < columns; ++x) {
        const double a = from + per * x;
        const double b = a + per;
        auto i0 = static_cast<std::int64_t>(std::floor(a / span));
        auto i1 = static_cast<std::int64_t>(std::ceil(b / span)) - 1;
        i0 = std::clamp<std::int64_t>(i0, 0, last);
        i1 = std::clamp<std::int64_t>(std::max(i1, i0), 0, last);
        Peak p = peaks[static_cast<std::size_t>(i0)];
        for (std::int64_t i = i0 + 1; i <= i1; ++i) {
            p.lo = std::min(p.lo, peaks[static_cast<std::size_t>(i)].lo);
            p.hi = std::max(p.hi, peaks[static_cast<std::size_t>(i)].hi);
        }
        if (a >= static_cast<double>(o.frames) || b <= 0.0) {
            p = {};
        }
        out[static_cast<std::size_t>(x)] = p;
    }
    return out;
}

WavePeaks::WavePeaks() : thread_([this] { run(); }) {}

WavePeaks::~WavePeaks()
{
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

std::shared_ptr<const PeakColumns> WavePeaks::get(const std::shared_ptr<const engine::Sample>& sound, int columns,
                                                  engine::SoundChannels channels)
{
    if (sound == nullptr || columns <= 0) {
        return nullptr;
    }
    channels = wave_channels(*sound, channels);
    std::lock_guard lock(mutex_);
    for (const auto& d : done_) {
        if (d->sound == sound.get() && d->channels == channels && d->columns == columns) {
            return d;
        }
    }
    const auto same = [&](const Job& j) { return j.sound == sound && j.channels == channels && j.columns == columns; };
    if (std::find_if(jobs_.begin(), jobs_.end(), same) == jobs_.end()) {
        jobs_.push_front({sound, columns, channels}); // the newest request first
        wake_.notify_one();
    }
    return nullptr;
}

std::shared_ptr<const WaveOverview> WavePeaks::overview(const std::shared_ptr<const engine::Sample>& sound,
                                                        engine::SoundChannels channels)
{
    if (sound == nullptr) {
        return nullptr;
    }
    channels = wave_channels(*sound, channels);
    std::lock_guard lock(mutex_);
    for (const auto& k : overviews_) {
        if (k.sound == sound && k.channels == channels) {
            return k.overview;
        }
    }
    const auto same = [&](const Job& j) { return j.sound == sound && j.channels == channels; };
    if (std::find_if(jobs_.begin(), jobs_.end(), same) == jobs_.end()) {
        jobs_.push_front({sound, 0, channels}); // the pyramid alone
        wake_.notify_one();
    }
    return nullptr;
}

void WavePeaks::keep_overview(const Job& job, const std::shared_ptr<const WaveOverview>& overview, double ms)
{
    ++stats_.overviews;
    stats_.last_overview_ms = ms;
    overviews_.insert(overviews_.begin(), Kept{job.sound, job.channels, overview});
    if (overviews_.size() > kept_overviews) {
        overviews_.pop_back(); // the sound may go once nothing else holds it
    }
}

bool WavePeaks::wait_idle(std::chrono::milliseconds timeout)
{
    std::unique_lock lock(mutex_);
    return idle_.wait_for(lock, timeout, [this] { return jobs_.empty() && !busy_; });
}

WavePeaks::Stats WavePeaks::stats() const
{
    std::lock_guard lock(mutex_);
    return stats_;
}

void WavePeaks::run()
{
    std::unique_lock lock(mutex_);
    for (;;) {
        wake_.wait(lock, [this] { return quit_ || !jobs_.empty(); });
        if (quit_) {
            return;
        }
        Job job = std::move(jobs_.front());
        jobs_.pop_front();
        busy_ = true;
        std::shared_ptr<const WaveOverview> overview;
        for (const auto& k : overviews_) {
            if (k.sound == job.sound && k.channels == job.channels) {
                overview = k.overview;
            }
        }
        lock.unlock();
        double overview_ms = -1.0;
        if (overview == nullptr) {
            const double t0 = now_ms_steady();
            overview = std::make_shared<const WaveOverview>(build_overview(*job.sound, job.channels));
            overview_ms = now_ms_steady() - t0;
        }
        const double t1 = now_ms_steady();
        if (job.columns <= 0) { // the pyramid alone (issue #97)
            lock.lock();
            if (overview_ms >= 0.0) {
                keep_overview(job, overview, overview_ms);
            }
            busy_ = false;
            if (jobs_.empty()) {
                idle_.notify_all();
            }
            continue;
        }
        auto columns = std::make_shared<PeakColumns>();
        columns->sound = job.sound.get();
        columns->channels = job.channels;
        columns->columns = job.columns;
        columns->peaks = column_peaks(*overview, 0.0, static_cast<double>(overview->frames), job.columns);
        const double columns_ms = now_ms_steady() - t1;
        lock.lock();
        if (overview_ms >= 0.0) {
            keep_overview(job, overview, overview_ms);
        }
        ++stats_.columns;
        stats_.last_columns_ms = columns_ms;
        // A column set names its sound by address: drop sets of sounds no
        // longer kept, so a new sound at a freed address never matches.
        std::erase_if(done_, [this](const std::shared_ptr<const PeakColumns>& d) {
            return std::none_of(overviews_.begin(), overviews_.end(),
                                [&](const Kept& k) { return k.sound.get() == d->sound; });
        });
        done_.insert(done_.begin(), std::move(columns));
        if (done_.size() > kept_columns) {
            done_.pop_back();
        }
        busy_ = false;
        if (jobs_.empty()) {
            idle_.notify_all();
        }
    }
}

// ---------------------------------------------------------------------------
// Layout

namespace {

// A strip in `r`: the S / E tabs on top, the overview and the wave (issue
// #97: the overview strip on top of the wave's rectangle), the L tabs under.
WaveStripLayout strip_in(const Rect& r) noexcept
{
    using namespace shape;
    WaveStripLayout s;
    const int wave_h = std::max(0, r.h - 2 * tab);
    const bool short_wave = wave_h < overview_short_below;
    const int oh = short_wave ? overview_h_short : overview_h;
    const int og = short_wave ? overview_gap_short : overview_gap;
    s.top_tabs = {r.x, r.y, r.w, tab};
    s.overview = {r.x, r.y + tab, r.w, oh};
    s.wave = {r.x, r.y + tab + oh + og, r.w, std::max(1, wave_h - oh - og)};
    s.bottom_tabs = {r.x, r.y + tab + wave_h, r.w, tab};
    return s;
}

// A zone of `rows` rows `gap` apart.
constexpr int zone_height(int rows, int gap) noexcept
{
    using namespace shape;
    return grid_top + rows * grid_row + (rows - 1) * gap + grid_bottom;
}

} // namespace

ShapeLayout layout_shape(int w, int h, bool has_b, engine::SoundSlot edited)
{
    using namespace shape;
    ShapeLayout l;
    const std::size_t ed = edited == engine::SoundSlot::b && has_b ? 1 : 0;
    const int iw = std::max(0, w - 2 * pad);
    l.header = {pad, 4, iw, header_h - 8};
    const int top = header_h;
    const bool wide = w >= zones_side_by_side_w;
    const int room = h - top - lane_gap - zone_h; // the lanes' (or the strip's), over the zones
    // Issue #467 (ADR 0491): two lanes squeeze the zones' row gaps (6 down
    // to 0) before giving way to one lane.
    const int room_squeezed = h - top - lane_gap - zone_height(grid_rows, 0);
    const int two_lanes_gap = std::clamp((room_squeezed - lane_gap - 2 * min_two_lane_h) / (grid_rows - 1), 0, grid_gap);
    l.mode = wide && (room_squeezed - lane_gap) / 2 >= min_two_lane_h ? ShapeMode::lanes
             : wide && room >= min_one_lane_h                          ? ShapeMode::lane
                                                                        : ShapeMode::pages;
    const int frame_w = std::max(0, w - lane_x - pad);
    const int ix = lane_x + lane_inset;
    const int inner_w = std::max(0, frame_w - 2 * lane_inset);
    const auto lane = [&](std::size_t i, int y, int lh) {
        auto& ln = l.lanes[i];
        ln.frame = {lane_x, y, frame_w, lh};
        l.strips[i] = strip_in({ix, y + 2, inner_w, lh - band_h - 2});
        ln.band = {ix, y + lh - band_h, inner_w, band_h};
        // The row is right-aligned (at most 552 px with SOUND and B's): the
        // name and the readout have the rest, one line (ADR 0491).
        const int text_w = std::max(0, inner_w - 572);
        ln.name = {ix, ln.band.y + (band_h - label_line_h) / 2, text_w, label_line_h};
        ln.info = ln.name;
    };
    const auto grid = [&](int zone_top, int rows, int gap) {
        l.zone_rows = rows;
        for (int r = 0; r < grid_rows; ++r) {
            l.rows[static_cast<std::size_t>(r)] = zone_top + grid_top + (r % rows) * (grid_row + gap);
        }
        return rows * grid_row + (rows - 1) * gap;
    };
    const int lane_max = band_h + 2 * tab + max_wave_h + 2;
    int zone_top = 0;
    int zone_gap = grid_gap;
    if (l.mode == ShapeMode::lanes) {
        zone_gap = two_lanes_gap;
        const int lanes_room = h - top - lane_gap - zone_height(grid_rows, zone_gap);
        const int lh = std::min((lanes_room - lane_gap) / 2, lane_max);
        lane(0, top, lh);
        lane(1, top + lh + lane_gap, lh);
        l.ab = {pad, top, ab_w, 2 * lh + lane_gap};
        zone_top = top + 2 * lh + 2 * lane_gap;
    } else if (l.mode == ShapeMode::lane) {
        const int lh = std::min(room, lane_max);
        lane(ed, top, lh);
        l.ab = {pad, top, ab_w, lh};
        zone_top = top + lh + lane_gap;
    }
    if (l.mode != ShapeMode::pages) {
        const int gh = grid(zone_top, grid_rows, zone_gap);
        l.source = {pad, l.rows[0], grid_w, gh};
        l.track = {w - pad - grid_w, l.rows[0], grid_w, gh};
        return l;
    }
    // Pages (1280; a block too short for a lane): the edited sound's strip
    // over one zone. A very short block squeezes the rows' gaps, then puts
    // fewer rows on a page, so the strip keeps its tabs and a wave.
    const int avail = h - top - lane_gap - min_strip_h - 4; // the strip and its frame
    int rows = 0; // no room for a row: the strip alone
    int gap = grid_gap;
    if (avail >= zone_height(3, grid_gap)) {
        rows = 3;
    } else if (avail >= zone_height(3, 0)) {
        rows = 3;
        gap = (avail - zone_height(3, 0)) / 2;
    } else if (avail >= zone_height(2, grid_gap)) {
        rows = 2;
    } else if (avail >= zone_height(1, grid_gap)) {
        rows = 1;
    }
    const int zh = rows > 0 ? zone_height(rows, gap) : -lane_gap;
    const int strip_h = std::clamp(h - top - lane_gap - zh, 0, 2 * tab + max_wave_h + 4);
    l.lanes[ed].frame = {lane_x, top, frame_w, strip_h};
    l.strips[ed] = strip_in({ix, top + 2, inner_w, std::max(0, strip_h - 4)});
    l.readout = {ix + 4, l.strips[ed].bottom_tabs.bottom() - 20, std::min(560, inner_w / 2), label_line_h};
    l.ab = {pad, top, ab_w, strip_h};
    zone_top = top + strip_h + lane_gap;
    if (rows == 0 || zone_top + zh > h) {
        l.zone_rows = 0;
        return l; // no whole row: the controls give way, not half drawn
    }
    const int gh = grid(zone_top, rows, gap);
    l.source = {pad, l.rows[0], grid_w, gh};
    l.page_tiles = {w - pad - page_tile_w, l.rows[0], page_tile_w, gh};
    return l;
}

Rect grid_cell(const ShapeLayout& layout, const Rect& zone, int col, int row, int span) noexcept
{
    using namespace shape;
    if (zone.empty() || row < 0 || row >= grid_rows) {
        return {};
    }
    return {zone.x + col * grid_col, layout.rows[static_cast<std::size_t>(row)], span * grid_col - 6, grid_row};
}

// ---------------------------------------------------------------------------
// A sound of the zone

engine::TrimSnap sound_snap(const engine::SoundShape& shape) noexcept
{
    return shape.mode == engine::TimeMode::seconds ? engine::TrimSnap::zero_x : engine::TrimSnap::sixteenth;
}

ShapeSound shape_sound(const engine::SamplerZone& zone, engine::SoundSlot slot)
{
    const engine::SamplerSound s = engine::sound_of(zone, slot);
    ShapeSound out;
    if (s.osc.on()) {
        // Issue #169: an oscillator (its sample fields are ignored).
        out.present = true;
        out.osc = s.osc;
        return out;
    }
    if (s.speech != nullptr) {
        // Issue #353: SPEECH (its sample fields are ignored).
        out.present = true;
        out.speech = s.speech;
        return out;
    }
    if (s.keymap != nullptr) {
        // Issue #199: a keymap (its sample fields are ignored).
        out.present = true;
        out.keymap = s.keymap;
        return out;
    }
    out.wave = s.source != nullptr ? s.source : s.sample;
    if (out.wave == nullptr) {
        return out;
    }
    out.present = true;
    out.shapeable = s.source != nullptr;
    out.frames = out.wave->frames();
    out.rate = out.wave->sample_rate();
    out.snap = sound_snap(s.shape);
    out.tempo_bpm = s.shape.tempo_bpm;
    out.beats_per_bar = s.shape.beats_per_bar;
    if (out.shapeable) {
        out.readout = engine::read_shape(*s.source, s.shape);
    } else {
        out.readout.start = 0;
        out.readout.end = out.frames;
        out.readout.frames = out.frames;
        out.readout.seconds = static_cast<double>(out.frames) / out.rate;
    }
    out.start = out.readout.start;
    out.end = out.readout.end;
    out.loop_on = s.loop.on;
    out.crossfade_ms = s.loop.crossfade_ms;
    const std::int64_t le = s.loop.end < 0 ? out.end : s.loop.end;
    out.loop_start = std::clamp(s.loop.start, out.start, out.end);
    out.loop_end = std::clamp(le, out.loop_start, out.end);
    out.view = whole_view(out.frames);
    // Issue #185: SLICES, the loop off there (0209).
    out.slicing = s.slices.slicing();
    if (out.slicing) {
        out.loop_on = false;
        const auto m = s.slices.markers();
        out.markers.assign(m.begin(), m.end());
    }
    // Issue #191: warp.
    out.shape = s.shape;
    {
        const auto w = s.shape.warp.markers();
        out.warp.assign(w.begin(), w.end());
    }
    out.warpable = out.shapeable && s.shape.mode == engine::TimeMode::bars && s.shape.keep_pitch;
    out.channels = wave_channels(*out.wave, s.shape.channels); // issue #295
    return out;
}

std::string_view wave_channels_tag(engine::SoundChannels channels) noexcept
{
    switch (channels) {
    case engine::SoundChannels::left: return "L ON BOTH";
    case engine::SoundChannels::right: return "R ON BOTH";
    case engine::SoundChannels::mono: return "MONO L+R";
    case engine::SoundChannels::stereo: break;
    }
    return {};
}

OscCycle osc_cycle(engine::OscWave wave, int points)
{
    OscCycle out;
    if (wave == engine::OscWave::none || points <= 0) {
        return out;
    }
    out.band = wave == engine::OscWave::noise;
    out.y.resize(static_cast<std::size_t>(points) + 1);
    std::uint32_t seed = 0x2545F491u; // NOISE: the same band every time
    for (int i = 0; i <= points; ++i) {
        const double p = static_cast<double>(i) / static_cast<double>(points);
        double v = 0.0;
        switch (wave) {
        case engine::OscWave::sine: v = std::sin(2.0 * 3.14159265358979323846 * p); break;
        case engine::OscWave::triangle: v = p < 0.5 ? -1.0 + 4.0 * p : 3.0 - 4.0 * p; break;
        case engine::OscWave::saw: v = i == points ? 1.0 : 2.0 * p - 1.0; break;
        case engine::OscWave::square: v = p < 0.5 ? 1.0 : -1.0; break;
        case engine::OscWave::noise:
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            v = static_cast<double>(seed >> 8) / 8388608.0 - 1.0;
            break;
        case engine::OscWave::none: break;
        }
        out.y[static_cast<std::size_t>(i)] = static_cast<float>(v);
    }
    return out;
}

double frame_x(const Rect& wave, std::int64_t frames, double frame) noexcept
{
    if (frames <= 0) {
        return wave.x;
    }
    return wave.x + frame / static_cast<double>(frames) * wave.w;
}

double x_frame(const Rect& wave, std::int64_t frames, double x) noexcept
{
    if (wave.w <= 0) {
        return 0.0;
    }
    return (x - wave.x) / wave.w * static_cast<double>(frames);
}

double frame_x(const Rect& wave, const WaveView& view, double frame) noexcept
{
    if (!view.valid()) {
        return wave.x;
    }
    return wave.x + (frame - view.from) / view.span() * wave.w;
}

double x_frame(const Rect& wave, const WaveView& view, double x) noexcept
{
    if (wave.w <= 0) {
        return view.from;
    }
    return view.from + (x - wave.x) / wave.w * view.span();
}

WaveView view_of(const ShapeSound& sound) noexcept
{
    return sound.view.valid() ? sound.view : whole_view(sound.frames);
}

// ---------------------------------------------------------------------------
// The visible range (issue #97)

WaveView whole_view(std::int64_t frames) noexcept
{
    return {0.0, static_cast<double>(std::max<std::int64_t>(frames, 0))};
}

double min_view_span(std::int64_t frames) noexcept
{
    const double f = static_cast<double>(std::max<std::int64_t>(frames, 1));
    return std::min(f, std::max(64.0, 16.0 * static_cast<double>(overview_base(frames))));
}

WaveView clamp_view(const WaveView& view, std::int64_t frames) noexcept
{
    const double total = static_cast<double>(std::max<std::int64_t>(frames, 0));
    if (total <= 0.0) {
        return {};
    }
    const double span = std::clamp(view.valid() ? view.span() : total, min_view_span(frames), total);
    const double from = std::clamp(view.from, 0.0, total - span);
    return {from, from + span};
}

WaveView view_around(std::int64_t frames, double centre, double span) noexcept
{
    return clamp_view({centre - span * 0.5, centre + span * 0.5}, frames);
}

bool in_view(const WaveView& view, double frame) noexcept
{
    return frame >= view.from && frame <= view.to;
}

WaveView zoom_view(const WaveView& view, std::int64_t frames, double anchor, double factor) noexcept
{
    const WaveView v = clamp_view(view, frames);
    if (!v.valid() || !(factor > 0.0)) {
        return v;
    }
    const double total = static_cast<double>(frames);
    const double span = std::clamp(v.span() / factor, min_view_span(frames), total);
    // The anchor keeps its place on screen.
    const double t = (std::clamp(anchor, v.from, v.to) - v.from) / v.span();
    const double from = std::clamp(anchor, v.from, v.to) - t * span;
    return clamp_view({from, from + span}, frames);
}

WaveView scroll_view(const WaveView& view, std::int64_t frames, double delta) noexcept
{
    const WaveView v = clamp_view(view, frames);
    return clamp_view({v.from + delta, v.to + delta}, frames);
}

WaveView fit_view(const ShapeSound& sound) noexcept
{
    if (sound.frames <= 0) {
        return {};
    }
    const double s = static_cast<double>(sound.start);
    const double e = static_cast<double>(sound.end);
    if (sound.start <= 0 && sound.end >= sound.frames) {
        return whole_view(sound.frames);
    }
    const double margin = std::max(0.0, e - s) / 16.0;
    const double from = std::max(0.0, s - margin);
    const double to = std::min(static_cast<double>(sound.frames), e + margin);
    return clamp_view({from, to}, sound.frames);
}

WaveView toggle_fit(const WaveView& view, const ShapeSound& sound) noexcept
{
    const WaveView fit = fit_view(sound);
    const WaveView v = clamp_view(view, sound.frames);
    const double tol = std::max(1.0, fit.span() * 1e-6);
    const bool fitted = std::abs(v.from - fit.from) <= tol && std::abs(v.to - fit.to) <= tol;
    return fitted ? whole_view(sound.frames) : fit;
}

WaveView reveal_at(const WaveView& view, std::int64_t frames, const Rect& wave, double frame, double x) noexcept
{
    const WaveView v = clamp_view(view, frames);
    if (wave.w <= 0 || !v.valid()) {
        return v;
    }
    const double now = x_frame(wave, v, x);
    return scroll_view(v, frames, frame - now);
}

double edge_scroll_frames(const WaveView& view, const Rect& wave, double x, double seconds) noexcept
{
    if (wave.w <= 0 || !view.valid() || !(seconds > 0.0)) {
        return 0.0;
    }
    const double zone = shape::edge_zone;
    const double left = static_cast<double>(wave.x) + zone - x;
    const double right = x - (static_cast<double>(wave.right()) - zone);
    const double depth = left > 0.0 ? -left : right > 0.0 ? right : 0.0;
    if (depth == 0.0) {
        return 0.0;
    }
    constexpr double full_px = 120.0;  // this far in (from the zone's inner side): full speed
    constexpr double views_per_s = 2.0;
    const double k = std::clamp(depth / full_px, -1.0, 1.0);
    return k * views_per_s * view.span() * seconds;
}

double zoom_amount(const WaveView& view, std::int64_t frames) noexcept
{
    const double total = static_cast<double>(frames);
    const double min = min_view_span(frames);
    if (!(total > min)) {
        return 0.0;
    }
    const WaveView v = clamp_view(view, frames);
    return std::clamp(std::log(total / v.span()) / std::log(total / min), 0.0, 1.0);
}

WaveView zoom_to_amount(const WaveView& view, std::int64_t frames, double amount) noexcept
{
    const double total = static_cast<double>(frames);
    const double min = min_view_span(frames);
    const WaveView v = clamp_view(view, frames);
    if (!(total > min) || !v.valid()) {
        return v;
    }
    const double span = total * std::pow(min / total, std::clamp(amount, 0.0, 1.0));
    return view_around(frames, (v.from + v.to) * 0.5, span);
}

double scroll_amount(const WaveView& view, std::int64_t frames) noexcept
{
    const WaveView v = clamp_view(view, frames);
    const double room = static_cast<double>(frames) - v.span();
    return room > 0.0 ? std::clamp(v.from / room, 0.0, 1.0) : 0.0;
}

WaveView scroll_to_amount(const WaveView& view, std::int64_t frames, double amount) noexcept
{
    const WaveView v = clamp_view(view, frames);
    const double room = static_cast<double>(frames) - v.span();
    const double from = room * std::clamp(amount, 0.0, 1.0);
    return clamp_view({from, from + v.span()}, frames);
}

int hit_overview(const ShapeLayout& layout, int x, int y) noexcept
{
    for (std::size_t i = 0; i < layout.strips.size(); ++i) {
        const Rect& o = layout.strips[i].overview;
        // Grabbed overview_grab tall, upward from the wave (never into it:
        // the wave is double-tapped and zoomed; the tabs above win).
        const int below = layout.strips[i].wave.y;
        const Rect grab{o.x, below - shape::overview_grab, o.w, shape::overview_grab};
        if (o.w > 0 && inside(grab, x, y)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

double overview_frame(const Rect& overview, std::int64_t frames, double x) noexcept
{
    return std::clamp(x_frame(overview, frames, x), 0.0, static_cast<double>(std::max<std::int64_t>(frames, 0)));
}

int hit_wave(const ShapeLayout& layout, int x, int y) noexcept
{
    for (std::size_t i = 0; i < layout.strips.size(); ++i) {
        if (inside(layout.strips[i].wave, x, y)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

double playhead_frame(const ShapeSound& sound, double position) noexcept
{
    const auto shaped = sound.readout.frames;
    if (shaped <= 0) {
        return static_cast<double>(sound.start) + position;
    }
    return static_cast<double>(sound.start) +
           position * static_cast<double>(sound.end - sound.start) / static_cast<double>(shaped);
}

std::string playhead_tag(const Playhead& head)
{
    const std::string name = note_name(head.note);
    return head.reverse ? "< " + name : name + " >";
}

std::vector<Playhead> playheads_of(const PlayheadsView& view, std::size_t track, engine::SoundSlot slot)
{
    std::vector<Playhead> out;
    const bool b = slot == engine::SoundSlot::b;
    for (std::size_t i = 0; i < view.count; ++i) {
        const auto& h = view.shown[i];
        if (h.track == track && h.b == b) {
            out.push_back(h);
        }
    }
    return out;
}

std::vector<GridLine> sixteenth_lines(const ShapeSound& sound, const WaveView& view, double width_px, double min_px)
{
    std::vector<GridLine> out;
    if (!(sound.tempo_bpm > 0.0) || !std::isfinite(sound.tempo_bpm) || sound.beats_per_bar == 0 ||
        sound.frames <= 0 || !(sound.rate > 0.0) || !view.valid() || !(width_px > 0.0)) {
        return out;
    }
    const double step = 15.0 * sound.rate / sound.tempo_bpm; // a 1/16 note in source frames
    const double px = width_px / view.span();                // px per frame
    // Every `stride` 1/16s: 1 (all), 4 (beats), or bars (and multiples of
    // bars when even those crowd).
    const std::int64_t bar16 = 4 * static_cast<std::int64_t>(sound.beats_per_bar);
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
    const double to = std::min(view.to, static_cast<double>(sound.frames));
    auto n = static_cast<std::int64_t>(std::ceil(std::max(view.from, 0.0) / step));
    n = std::max<std::int64_t>(stride, (n + stride - 1) / stride * stride);
    out.reserve(256);
    for (; static_cast<double>(n) * step < to && out.size() < 1024; n += stride) {
        GridLine line;
        line.frame = static_cast<double>(n) * step;
        line.level = n % bar16 == 0 ? GridLine::Level::bar
                     : n % 4 == 0   ? GridLine::Level::beat
                                    : GridLine::Level::sixteenth;
        out.push_back(line);
    }
    return out;
}

// ---------------------------------------------------------------------------
// The envelope

namespace {
double source_fps(const ShapeSound& s) noexcept
{
    const double speed = s.readout.speed > 0.0 ? s.readout.speed : 1.0;
    return s.rate * speed;
}
double played_seconds(const ShapeSound& s) noexcept
{
    return static_cast<double>(s.end - s.start) / source_fps(s);
}
// ADR 0134: the loop off, the drawn envelope past E is cut there (half a
// frame of slack: a release that ends at E is not cut).
void cut_at_end(EnvelopeGeometry& g, const ShapeSound& s)
{
    const double E = static_cast<double>(s.end);
    if (s.loop_on || !(g.points.back()[0] > E + 0.5)) {
        return;
    }
    std::size_t k = 1;
    while (k < g.points.size() && g.points[k][0] <= E) {
        ++k;
    }
    const auto& p0 = g.points[k - 1];
    const auto& p1 = g.points[k];
    const double t = p1[0] > p0[0] ? (E - p0[0]) / (p1[0] - p0[0]) : 0.0;
    g.cut = true;
    g.cut_at = {E, p0[1] + std::clamp(t, 0.0, 1.0) * (p1[1] - p0[1])};
    g.cut_index = k;
    g.points.insert(g.points.begin() + static_cast<std::ptrdiff_t>(k), g.cut_at);
}
} // namespace

EnvelopeGeometry envelope_geometry(const engine::AmpEnvelopeSettings& amp, const ShapeSound& s, int n)
{
    EnvelopeGeometry g;
    n = std::max(2, n);
    const double fps = source_fps(s);
    const double S = static_cast<double>(s.start);
    const auto at = [&](double t) { return S + t * fps; };
    const double A = std::clamp(amp.attack_seconds, 0.0, engine::AmpEnvelopeSettings::max_seconds);
    const double D = std::clamp(amp.decay_seconds, 0.0, engine::AmpEnvelopeSettings::max_seconds);
    const double R = std::clamp(amp.release_seconds, 0.0, engine::AmpEnvelopeSettings::max_seconds);
    const double sus = std::clamp(static_cast<double>(amp.sustain_level), 0.0, 1.0);
    const double off = std::max(A + D, played_seconds(s) - R);
    g.note_off_seconds = off;
    g.points.push_back({S, A > 0.0 ? 0.0 : 1.0});
    g.points.push_back({at(A), 1.0});
    for (int i = 1; i <= n && D > 0.0; ++i) {
        const double p = static_cast<double>(i) / n;
        g.points.push_back({at(A + p * D), sus + (1.0 - sus) * engine::AmpEnvelope::curve(p)});
    }
    if (D <= 0.0) {
        g.points.push_back({at(A), sus});
    }
    g.points.push_back({at(off), sus});
    for (int i = 1; i <= n && R > 0.0; ++i) {
        const double p = static_cast<double>(i) / n;
        g.points.push_back({at(off + p * R), sus * engine::AmpEnvelope::curve(p)});
    }
    if (R <= 0.0) {
        g.points.push_back({at(off), 0.0});
    }
    g.a = {at(A), 1.0};
    g.d = {at(A + D), sus};
    g.r = {at(off), sus};
    cut_at_end(g, s);
    return g;
}

double pitch_level(double semitones) noexcept
{
    constexpr double max = engine::PitchEnvSettings::max_semitones;
    return 0.5 + 0.5 * std::clamp(semitones, -max, max) / max;
}

double level_pitch(double level) noexcept
{
    constexpr double max = engine::PitchEnvSettings::max_semitones;
    return std::round((std::clamp(level, 0.0, 1.0) - 0.5) * 2.0 * max) + 0.0; // + 0.0: never -0
}

EnvelopeGeometry pitch_env_geometry(const engine::PitchEnvSettings& pitch, const ShapeSound& s, int n)
{
    EnvelopeGeometry g;
    n = std::max(2, n);
    engine::PitchEnvSettings p = pitch;
    engine::clamp_pitch_env(p);
    const double fps = source_fps(s);
    const double S = static_cast<double>(s.start);
    const double end = S + p.decay_seconds * fps;
    // The engine's own fall, at `n` frames over P.DECAY.
    const auto targets = engine::pitch_env_targets(p, static_cast<double>(n) / p.decay_seconds);
    g.points.reserve(static_cast<std::size_t>(n) + 3);
    for (int i = 0; i <= n; ++i) {
        const double share = std::exp(-targets.falloff * i);
        g.points.push_back({S + (end - S) * i / n, pitch_level(p.semitones * share)});
    }
    g.points.push_back({std::max(end, static_cast<double>(s.end)), pitch_level(0.0)});
    g.a = {S, pitch_level(p.semitones)};
    g.d = {end, pitch_level(p.semitones)};
    g.r = g.d;
    g.note_off_seconds = played_seconds(s);
    cut_at_end(g, s);
    return g;
}

EnvelopeGeometry view_env_geometry(const engine::SamplerZone& zone, EnvView env, const ShapeSound& s, int n)
{
    return env == EnvView::pitch ? pitch_env_geometry(zone.pitch_env, s, 2 * n)
                                 : envelope_geometry(shape_envelope(zone, env), s, n);
}

const engine::AmpEnvelopeSettings& shape_envelope(const engine::SamplerZone& zone, EnvView env) noexcept
{
    return env == EnvView::filter ? zone.filter.envelope : env == EnvView::fm ? zone.fm.envelope : zone.amp;
}

engine::AmpEnvelopeSettings& shape_envelope(engine::SamplerZone& zone, EnvView env) noexcept
{
    return env == EnvView::filter ? zone.filter.envelope : env == EnvView::fm ? zone.fm.envelope : zone.amp;
}

std::string_view env_view_name(EnvView env) noexcept
{
    switch (env) {
    case EnvView::amp: return "AMP";
    case EnvView::filter: return "FILTER";
    case EnvView::fm: return "FM";
    case EnvView::pitch: return "PITCH";
    }
    return "AMP";
}

bool past_e(const EnvelopeGeometry& g, const std::array<double, 2>& point) noexcept
{
    return g.cut && point[0] > g.cut_at[0] + 0.5;
}

std::optional<Rect> cut_tag_rect(const Rect& wave, const WaveView& view, const EnvelopeGeometry& g,
                                 int text_w) noexcept
{
    if (!g.cut || !view.valid() || !in_view(view, g.cut_at[0])) {
        return std::nullopt;
    }
    const int w = std::max(0, text_w) + 10;
    const int h = shape::tag_h;
    const int ex = static_cast<int>(std::lround(frame_x(wave, view, g.cut_at[0])));
    int x = ex + 4;
    if (x + w > wave.right()) {
        x = ex - 4 - w;
    }
    const int y = static_cast<int>(std::lround(level_y(wave, g.cut_at[1]))) - h / 2;
    return Rect{x, std::clamp(y, wave.y, std::max(wave.y, wave.bottom() - h)), w, h};
}

double level_y(const Rect& wave, double level) noexcept
{
    const double inset = 4.0;
    return wave.y + inset + (1.0 - level) * (wave.h - 2.0 * inset);
}

double y_level(const Rect& wave, double y) noexcept
{
    const double inset = 4.0;
    const double h = wave.h - 2.0 * inset;
    if (h <= 0.0) {
        return 1.0;
    }
    return std::clamp(1.0 - (y - wave.y - inset) / h, 0.0, 1.0);
}

std::array<int, 2> envelope_handle_centre(const Rect& wave, std::int64_t frames, const std::array<double, 2>& point,
                                          const Rect& bounds) noexcept
{
    return envelope_handle_centre(wave, whole_view(frames), point, bounds);
}

std::array<int, 2> envelope_handle_centre(const Rect& wave, const WaveView& view, const std::array<double, 2>& point,
                                          const Rect& bounds) noexcept
{
    const int r = shape::env_handle / 2;
    const int x = static_cast<int>(std::lround(std::clamp(frame_x(wave, view, point[0]), -1e6, 1e6)));
    const int y = static_cast<int>(std::lround(level_y(wave, point[1])));
    return {std::clamp(x, bounds.x + r, std::max(bounds.x + r, bounds.right() - r)), y};
}

// ---------------------------------------------------------------------------
// Handles and dragging

std::string_view handle_name(Handle handle) noexcept
{
    switch (handle) {
    case Handle::start: return "START";
    case Handle::end: return "END";
    case Handle::loop_start: return "LOOP START";
    case Handle::loop_end: return "LOOP END";
    case Handle::attack: return "ATTACK";
    case Handle::decay: return "DECAY";
    case Handle::release: return "RELEASE";
    case Handle::pitch: return "PITCH";
    case Handle::none: break;
    }
    return "";
}

Rect tab_rect(const WaveStripLayout& strip, std::int64_t frames, double frame, bool top, const Rect& bounds) noexcept
{
    return tab_rect(strip, whole_view(frames), frame, top, bounds);
}

Rect tab_rect(const WaveStripLayout& strip, const WaveView& view, double frame, bool top, const Rect& bounds) noexcept
{
    const int t = shape::tab;
    const int cx = static_cast<int>(std::lround(std::clamp(frame_x(strip.wave, view, frame), -1e6, 1e6)));
    const int x = std::clamp(cx - t / 2, bounds.x, std::max(bounds.x, bounds.right() - t));
    return {x, top ? strip.top_tabs.y : strip.bottom_tabs.y, t, t};
}

namespace {
// hit_handle with the envelope's drawn curve: A, D and R, or (`pitch`) its
// one handle at `d`.
template <typename Geometry>
HandleHit hit_handles(const ShapeLayout& layout, const std::array<ShapeSound, 2>& sounds, const Geometry& geometry,
                      bool pitch, int x, int y, const Rect& bounds)
{
    HandleHit best;
    double best_d = 1e30;
    const auto consider = [&](const Rect& r, Handle h, engine::SoundSlot slot) {
        if (!inside(r, x, y)) {
            return;
        }
        const double dx = x - (r.x + r.w * 0.5);
        const double dy = y - (r.y + r.h * 0.5);
        const double d = dx * dx + dy * dy;
        if (d < best_d) {
            best_d = d;
            best = {h, slot};
        }
    };
    for (std::size_t i = 0; i < sounds.size(); ++i) {
        const auto& s = sounds[i];
        if (!s.present || !s.shapeable || !layout.shown(i)) {
            continue;
        }
        const auto& strip = layout.strips[i];
        const auto slot = i == 0 ? engine::SoundSlot::a : engine::SoundSlot::b;
        consider(tab_rect(strip, view_of(s), static_cast<double>(s.start), true, bounds), Handle::start, slot);
        consider(tab_rect(strip, view_of(s), static_cast<double>(s.end), true, bounds), Handle::end, slot);
        if (s.loop_on && !s.warp_edit) { // issue #191: the loop is locked in the WARP view
            consider(tab_rect(strip, view_of(s), static_cast<double>(s.loop_start), false, bounds), Handle::loop_start,
                     slot);
            consider(tab_rect(strip, view_of(s), static_cast<double>(s.loop_end), false, bounds), Handle::loop_end,
                     slot);
        }
    }
    if (best.handle != Handle::none || !sounds[0].present || !layout.shown(0) || sounds[0].is_osc() || sounds[0].is_keymap() ||
        sounds[0].is_speech()) {
        return best; // issue #169: an oscillator's display has no envelope handles
    }
    // The envelope, on A's wave.
    const auto& strip = layout.strips[0];
    const EnvelopeGeometry g = geometry(sounds[0]);
    const auto grab = [&](const std::array<double, 2>& p, Handle h) {
        if (!in_view(view_of(sounds[0]), p[0])) {
            return; // off the view (issue #97): not shown, not grabbed
        }
        const auto c = envelope_handle_centre(strip.wave, view_of(sounds[0]), p, bounds);
        const int r = shape::env_grab / 2;
        consider({c[0] - r, c[1] - r, shape::env_grab, shape::env_grab}, h, engine::SoundSlot::a);
    };
    if (pitch) {
        grab(g.d, Handle::pitch);
        return best;
    }
    grab(g.a, Handle::attack);
    grab(g.d, Handle::decay);
    grab(g.r, Handle::release);
    return best;
}
} // namespace

HandleHit hit_handle(const ShapeLayout& layout, const std::array<ShapeSound, 2>& sounds,
                     const engine::AmpEnvelopeSettings& amp, int x, int y, const Rect& bounds)
{
    return hit_handles(
        layout, sounds, [&](const ShapeSound& s) { return envelope_geometry(amp, s, 2); }, false, x, y, bounds);
}

HandleHit hit_handle(const ShapeLayout& layout, const std::array<ShapeSound, 2>& sounds,
                     const engine::SamplerZone& zone, EnvView env, int x, int y, const Rect& bounds)
{
    return hit_handles(
        layout, sounds, [&](const ShapeSound& s) { return view_env_geometry(zone, env, s, 2); },
        env == EnvView::pitch, x, y, bounds);
}

engine::SamplerZone drag_handle(const engine::SamplerZone& zone, engine::SoundSlot slot, Handle handle, double frame,
                                double level, bool snap, EnvView env)
{
    engine::SamplerZone z = zone;
    const ShapeSound s = shape_sound(zone, slot);
    if (!s.present) {
        return z;
    }
    engine::SamplerSound snd = engine::sound_of(z, slot);
    const auto snapped = [&](double f) {
        auto i = static_cast<std::int64_t>(std::llround(std::clamp(f, 0.0, static_cast<double>(s.frames))));
        if (snap && snd.source != nullptr) {
            i = engine::snap_trim_point(*snd.source, i, s.snap, s.tempo_bpm, s.beats_per_bar);
        }
        return i;
    };
    const auto min_loop = static_cast<std::int64_t>(min_loop_frames);
    switch (handle) {
    case Handle::start:
        if (snd.source == nullptr) {
            return z;
        }
        snd.shape.start = std::clamp<std::int64_t>(snapped(frame), 0, std::max<std::int64_t>(0, s.end - 1));
        break;
    case Handle::end:
        if (snd.source == nullptr) {
            return z;
        }
        snd.shape.end = std::clamp<std::int64_t>(snapped(frame), std::min(s.start + 1, s.frames), s.frames);
        break;
    case Handle::loop_start: {
        if (snd.source == nullptr || !s.loop_on) {
            return z;
        }
        const std::int64_t hi = std::max(s.start, s.loop_end - min_loop);
        snd.loop.start = std::clamp<std::int64_t>(snapped(frame), s.start, hi);
        snd.loop.end = s.loop_end;
        break;
    }
    case Handle::loop_end: {
        if (snd.source == nullptr || !s.loop_on) {
            return z;
        }
        const std::int64_t lo = std::min(s.end, s.loop_start + min_loop);
        snd.loop.end = std::clamp<std::int64_t>(snapped(frame), lo, s.end);
        snd.loop.start = s.loop_start;
        break;
    }
    case Handle::attack:
    case Handle::decay:
    case Handle::release: {
        // The envelope is the zone's (both sounds), drawn on A: the amp's or
        // the filter's, as the view has it (issue #152).
        const ShapeSound a = slot == engine::SoundSlot::a ? s : shape_sound(zone, engine::SoundSlot::a);
        const double t = (frame - static_cast<double>(a.start)) / source_fps(a);
        auto& amp = shape_envelope(z, env);
        const double max = engine::AmpEnvelopeSettings::max_seconds;
        const auto sus = static_cast<float>(std::clamp(level, 0.0, 1.0));
        if (handle == Handle::attack) {
            amp.attack_seconds = std::clamp(t, 0.0, max);
        } else if (handle == Handle::decay) {
            amp.decay_seconds = std::clamp(t - std::clamp(amp.attack_seconds, 0.0, max), 0.0, max);
            amp.sustain_level = sus;
        } else {
            amp.release_seconds = std::clamp(played_seconds(a) - t, 0.0, max);
            amp.sustain_level = sus;
        }
        return z;
    }
    case Handle::pitch: {
        // Issue #358: the zone's (both sounds), drawn on A.
        const ShapeSound a = slot == engine::SoundSlot::a ? s : shape_sound(zone, engine::SoundSlot::a);
        z.pitch_env.decay_seconds = (frame - static_cast<double>(a.start)) / source_fps(a);
        z.pitch_env.semitones = level_pitch(level);
        engine::clamp_pitch_env(z.pitch_env);
        return z;
    }
    case Handle::none: return z;
    }
    engine::set_sound(z, slot, snd);
    return z;
}

// ---------------------------------------------------------------------------
// Text

std::string time_text(double seconds)
{
    if (!std::isfinite(seconds) || seconds < 0.0) {
        seconds = 0.0;
    }
    const auto ms = static_cast<long long>(std::llround(seconds * 1000.0));
    char buf[32];
    std::snprintf(buf, sizeof buf, "%02lld:%02lld.%03lld", ms / 60000, (ms / 1000) % 60, ms % 1000);
    return buf;
}

std::string bar_position_text(const ShapeSound& s, double frame)
{
    if (!(s.tempo_bpm > 0.0) || s.beats_per_bar == 0) {
        return "BAR -";
    }
    const double beat_frames = 60.0 * s.rate / s.tempo_bpm;
    const double beats = std::max(0.0, frame / beat_frames + 1e-9);
    const auto bar = static_cast<long long>(std::floor(beats / s.beats_per_bar)) + 1;
    const double in_bar = beats - static_cast<double>(bar - 1) * s.beats_per_bar;
    const auto beat = static_cast<long long>(std::floor(in_bar)) + 1;
    const auto sixteenth = static_cast<long long>(std::floor((in_bar - std::floor(in_bar)) * 4.0)) + 1;
    return "BAR " + std::to_string(bar) + "." + std::to_string(beat) + "." + std::to_string(sixteenth);
}

std::string snap_text(engine::TrimSnap snap, bool snapping)
{
    return std::string("SNAP: ") + (snapping ? engine::trim_snap_name(snap) : "FREE");
}

std::string shape_lane_name(const engine::SamplerZone& zone, engine::SoundSlot slot)
{
    const std::string name = slot == engine::SoundSlot::b ? "B" : "A";
    const std::string dot = "  \xc2\xb7  ";
    const ShapeSound s = shape_sound(zone, slot);
    if (!s.present) {
        return name + dot + (slot == engine::SoundSlot::b ? "NO B" : "NO SOUND");
    }
    if (s.is_osc()) {
        return name + dot + "OSC " + std::string(osc_wave_name(s.osc.wave));
    }
    if (s.is_speech()) {
        return name + dot + "SPEECH";
    }
    if (s.is_keymap()) {
        return name + dot + "KEYMAP";
    }
    std::string out = name + dot + (s.slicing ? "SLICES" : "SAMPLE");
    if (const auto tag = wave_channels_tag(s.channels); !tag.empty()) {
        out += dot + std::string(tag); // issue #295: what the wave shows
    }
    return out;
}

std::string shape_lane_readout(const engine::SamplerZone& zone, const ShapeSound& s, engine::SoundSlot slot)
{
    if (!s.present) {
        return {}; // B's lane says what makes one
    }
    if (s.is_osc()) {
        char c[16];
        std::snprintf(c, sizeof c, "%+03d", static_cast<int>(std::lround(s.osc.cents)));
        return std::string("OCT ") + (s.osc.oct >= 0 ? "+" : "") + std::to_string(s.osc.oct) + "  " + c + " CT  " +
               (s.osc.free ? "FREE" : "PHASE 0") + "  ONE CYCLE";
    }
    if (s.is_speech()) {
        const auto& st = s.speech->settings();
        return std::to_string(st.words_per_minute) + " WORDS A MINUTE";
    }
    if (s.is_keymap()) {
        return keymap_text(*s.keymap);
    }
    const auto secs = [&](std::int64_t f) { return time_text(static_cast<double>(f) / s.rate); };
    std::string out = "S " + secs(s.start) + "  E " + secs(s.end);
    if (s.slicing) {
        return std::to_string(s.markers.size()) + " SLICES  " + out;
    }
    if (s.shapeable) {
        out += "  " + fixed(s.readout.bars, 2) + " BARS";
    }
    if (s.loop_on) {
        out += "  LOOP " + secs(s.loop_start) + " -> " + secs(s.loop_end);
    }
    if (const char* refusal = engine::direction_refusal(zone, slot)) {
        out += std::string("  ") + refusal;
    } else if (engine::direction_of(zone, slot) == engine::PlayDirection::reverse) {
        out += "  REV: PLAYS E -> S";
    } else if (engine::direction_of(zone, slot) == engine::PlayDirection::ping_pong) {
        out += "  P-P: ALTERNATING";
    }
    return out;
}

std::string shape_readout(const engine::SamplerZone& zone, const std::array<ShapeSound, 2>& sounds,
                          const HandleHit& dragging, bool snapping, EnvView env)
{
    const auto& a = sounds[0];
    if (!a.present) {
        return "NO SOUND";
    }
    const auto secs = [](const ShapeSound& s, double f) { return time_text(f / s.rate); };
    if (dragging.handle != Handle::none) {
        const bool is_b = dragging.slot == engine::SoundSlot::b;
        const auto& s = is_b ? sounds[1] : a;
        const bool envelope = dragging.handle == Handle::attack || dragging.handle == Handle::decay ||
                              dragging.handle == Handle::release;
        std::string out = is_b ? "B " : "";
        if (dragging.handle == Handle::pitch) {
            // Issue #358: both values as their knobs read, without the padding.
            const auto value = [](ShapeCtl c, double v) {
                const std::string t = shape_ctl_value_text(c, static_cast<float>(v)).value_or("");
                return t.substr(std::min(t.find_first_not_of(' '), t.size()));
            };
            out += "PITCH " + value(ShapeCtl::pitch_env, zone.pitch_env.semitones) + ", P.DECAY " +
                   value(ShapeCtl::pitch_decay, zone.pitch_env.decay_seconds);
            if (pitch_env_geometry(zone.pitch_env, a, 2).cut) {
                out += " \xc2\xb7 CUT AT E";
            }
            return out;
        }
        if (envelope && env != EnvView::amp) {
            out += std::string(env_view_name(env)) + " "; // "FILTER ", "FM " (issue #171)
        }
        out += std::string(handle_name(dragging.handle)) + "  ";
        const std::string how = !snapping ? "FREE" : engine::trim_snap_name(s.snap);
        const auto landed = [&](double f) {
            return snapping && s.snap == engine::TrimSnap::sixteenth ? bar_position_text(s, f) : how;
        };
        const auto& amp = shape_envelope(zone, env);
        switch (dragging.handle) {
        case Handle::start:
            out += secs(s, static_cast<double>(s.start)) + ", " + landed(static_cast<double>(s.start));
            break;
        case Handle::end:
            out += secs(s, static_cast<double>(s.end)) + ", " + landed(static_cast<double>(s.end)) + ", " +
                   fixed(s.readout.bars, 2) + " BARS";
            break;
        case Handle::loop_start:
        case Handle::loop_end: {
            const double at = static_cast<double>(dragging.handle == Handle::loop_start ? s.loop_start : s.loop_end);
            out += secs(s, static_cast<double>(s.loop_start)) + " -> " + secs(s, static_cast<double>(s.loop_end)) +
                   ", " + landed(at) + ", X-FADE " + fixed(s.crossfade_ms, 0) + " MS";
            break;
        }
        case Handle::attack: out += fixed(amp.attack_seconds, 3) + " S"; break;
        case Handle::decay:
            out += fixed(amp.decay_seconds, 3) + " S, SUSTAIN " + fixed(amp.sustain_level, 2);
            break;
        case Handle::release:
            out += fixed(amp.release_seconds, 3) + " S, SUSTAIN " + fixed(amp.sustain_level, 2);
            break;
        case Handle::pitch:
        case Handle::none: break;
        }
        if (envelope && envelope_geometry(amp, a, 2).cut) {
            out += " \xc2\xb7 CUT AT E"; // ADR 0134
        }
        return out;
    }
    if (a.is_osc()) {
        // Issue #169: an oscillator has no S, E or loop: its wave, the
        // shift and the phase; B's after it.
        const auto osc_line = [](const engine::OscSettings& o) {
            char c[16];
            std::snprintf(c, sizeof c, "%+03d", static_cast<int>(std::lround(o.cents)));
            std::string s = "OSC " + std::string(osc_wave_name(o.wave));
            s += std::string("  OCT ") + (o.oct >= 0 ? "+" : "") + std::to_string(o.oct) + "  " + c + " CT  " +
                 (o.free ? "FREE" : "PHASE 0");
            return s;
        };
        std::string out = osc_line(a.osc);
        if (sounds[1].is_osc()) {
            out = "A " + out + "  \xc2\xb7  B " + osc_line(sounds[1].osc);
        }
        return out;
    }
    if (a.is_speech()) {
        // Issue #353: its RATE (its panel says the rest); B's after it.
        const auto line = [](const engine::SpeechSettings& s) {
            return "SPEECH  " + std::to_string(s.words_per_minute) + " WORDS A MINUTE";
        };
        std::string out = line(a.speech->settings());
        if (sounds[1].is_speech()) {
            out = "A " + out + "  \xc2\xb7  B " + line(sounds[1].speech->settings());
        }
        return out;
    }
    if (a.is_keymap()) {
        // Issue #199 (ADR 0223): a keymap has no S, E or loop of its own
        // (each zone has its own): its zones and key span, B's after it;
        // the direction as for a sample (zones without a loop play forward).
        std::string out = keymap_text(*a.keymap);
        if (sounds[1].is_keymap()) {
            out = "A " + out + "  \xc2\xb7  B " + keymap_text(*sounds[1].keymap);
        }
        out += "  READ-ONLY";
        if (zone.direction == engine::PlayDirection::reverse) {
            out += "  REV: EACH ZONE BACKWARDS";
        } else if (zone.direction == engine::PlayDirection::ping_pong) {
            out += "  P-P: LOOPED ZONES ALTERNATE";
        }
        return out;
    }
    std::string out = "S " + secs(a, static_cast<double>(a.start)) + "  E " + secs(a, static_cast<double>(a.end));
    if (a.shapeable) {
        out += "  " + fixed(a.readout.bars, 2) + " BARS";
    }
    if (a.loop_on) {
        out += "  LOOP " + secs(a, static_cast<double>(a.loop_start)) + " -> " +
               secs(a, static_cast<double>(a.loop_end));
    }
    if (const char* refusal = engine::direction_refusal(zone)) {
        out += std::string("  ") + refusal;
    } else if (zone.direction == engine::PlayDirection::reverse) {
        out += "  REV: PLAYS E -> S";
    } else if (zone.direction == engine::PlayDirection::ping_pong) {
        out += "  P-P: ALTERNATING";
    }
    // Issue #295: what the wave shows of a stereo sound played as one signal
    // (with B, each sound's own line says it).
    if (const auto tag = wave_channels_tag(a.channels); !tag.empty() && !sounds[1].present) {
        out += "  " + std::string(tag);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Debug

namespace {
std::optional<ShapeDemo> parse_shape_demo_state(std::string_view name);
} // namespace

std::optional<ShapeDemo> parse_shape_demo(std::string_view name)
{
    // "-p<n>": the controls' page n (issue #83).
    int page = 0;
    if (const auto at = name.rfind("-p"); at != std::string_view::npos && at + 2 < name.size()) {
        const auto digits = name.substr(at + 2);
        if (std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            page = std::max(0, std::stoi(std::string(digits)) - 1);
            name = name.substr(0, at);
        }
    }
    // Issue #97: "-zoom", "-whole", "-zooming", "-fit": the view.
    auto view = ShapeDemo::View::fit;
    for (const auto& [suffix, v] : {std::pair<std::string_view, ShapeDemo::View>{"-zooming", ShapeDemo::View::zooming},
                                    {"-zoom", ShapeDemo::View::zoom},
                                    {"-whole", ShapeDemo::View::whole},
                                    {"-fit", ShapeDemo::View::fit}}) {
        if (name.size() > suffix.size() && name.ends_with(suffix)) {
            view = v;
            name = name.substr(0, name.size() - suffix.size());
            break;
        }
    }
    const bool vari = name.ends_with("-vari"); // issue #297
    if (vari) {
        name = name.substr(0, name.size() - 5);
    }
    auto d = parse_shape_demo_state(name);
    if (d) {
        d->vari = vari;
        d->page = page;
        d->view = view;
    }
    return d;
}

namespace {

std::optional<ShapeDemo> parse_shape_demo_state(std::string_view name)
{
    ShapeDemo d;
    if (name == "tape" || name == "filterkey") {
        d.loop = true;
        d.tape = true;
        d.filter = true;
        d.playheads = true;
        d.filter_key = name == "filterkey"; // issue #440
        return d;
    }
    if (name == "take") {
        d.trim = true;
        d.playheads = true;
        return d;
    }
    if (name == "struck") {
        d.direction = engine::PlayDirection::ping_pong;
        return d;
    }
    if (name == "a" || name == "nob") {
        d.edit_b = name == "nob"; // issue #447: the Sound toggle on B, no B
        return d;
    }
    if (name == "ab" || name == "removeb") {
        d.b = true;
        d.playheads = true;
        d.remove_b = name == "removeb"; // issue #436: REMOVE B armed
        return d;
    }
    if (name == "loop") {
        d.loop = true;
        d.playheads = true;
        return d;
    }
    if (name == "pingpong") {
        d.loop = true;
        d.direction = engine::PlayDirection::ping_pong;
        d.playheads = true;
        return d;
    }
    if (name == "reverse") {
        d.direction = engine::PlayDirection::reverse;
        d.playheads = true;
        return d;
    }
    if (name == "playheads") {
        d.playheads = true;
        return d;
    }
    if (name == "drag") {
        d.drag = Handle::end;
        return d;
    }
    // ADR 0134: the envelope runs past E with the loop off.
    if (name == "cut") {
        d.cut = true;
        return d;
    }
    if (name == "cutdrag") {
        d.cut = true;
        d.drag = Handle::decay;
        return d;
    }
    // Issue #199: a 120-zone keymap.
    if (name == "keymap") {
        d.keymap = true;
        d.filter = true;
        d.playheads = true;
        return d;
    }
    // Issue #353: SPEECH.
    if (name == "speech" || name == "speechab" || name == "robot" || name == "speechlist" || name == "speechmaking" ||
        name == "speechja" || name == "world" || name == "speechvoices") {
        d.speech = true;
        d.robot = name == "robot";
        d.world = name == "world";                // issue #431
        d.speech_voices = name == "speechvoices"; // issue #431
        d.b = d.robot || name == "speechab";
        d.speech_list = name == "speechlist";
        d.speech_ja = name == "speechja";
        d.speech_making = name == "speechmaking";
        d.filter = true;
        d.playheads = true;
        return d;
    }
    // Issue #169: oscillators (A; A and B).
    if (name == "osc" || name == "oscab") {
        d.osc = true;
        d.b = name == "oscab";
        d.filter = true;
        d.playheads = true;
        return d;
    }
    // Issue #152: the FILTER envelope chosen, the amp's ghosted.
    if (name == "fenv") {
        d.filter = true;
        d.filter_env = true;
        d.playheads = true;
        return d;
    }
    // Issue #334: a pitch envelope, its view chosen (issue #358).
    if (name == "pitchenv") {
        d.filter = true;
        d.filter_env = true;
        d.pitch_env = true;
        d.playheads = true;
        return d;
    }
    // Issue #171: FM on, the FM envelope chosen, the other two ghosted.
    if (name == "fm") {
        d.filter = true;
        d.filter_env = true;
        d.fm = true;
        d.playheads = true;
        return d;
    }
    // Issue #174: the loop on, the tempo strip open.
    if (name == "oscstrip") { // issue #353
        d.osc_strip = true;
        return d;
    }
    if (name == "tempo") {
        d.loop = true;
        d.tempo = true;
        d.playheads = true;
        return d;
    }
    // Issue #185: A in SLICES with 32 markers, two slices playing.
    if (name == "slices") {
        d.slices = true;
        d.playheads = true;
        return d;
    }
    // Issue #189: BARS with KEEP PITCH, always stretching.
    if (name == "stretch") {
        d.stretch = true;
        d.playheads = true;
        return d;
    }
    // Issue #191: 32 warp markers, the WARP view on.
    if (name == "warp") {
        d.warp = true;
        d.playheads = true;
        return d;
    }
    // Issue #295: a silent left side, CHANNELS R.
    if (name == "channels") {
        d.channels = true;
        d.playheads = true;
        return d;
    }
    return std::nullopt;
}

} // namespace

engine::SamplerZone demo_shape_zone(const ShapeDemo& demo, double rate)
{
    engine::SamplerZone z;
    // A: 4 bars at 120 BPM, stereo: a low hit on every beat, a noise burst on
    // the off-beats, a quiet tone under it.
    const auto beat = static_cast<std::int64_t>(std::llround(rate * 0.5));
    const std::int64_t frames = beat * 16;
    std::vector<float> l(static_cast<std::size_t>(frames));
    std::vector<float> r(static_cast<std::size_t>(frames));
    std::uint32_t seed = 0x1234567u;
    const auto noise = [&seed] {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(static_cast<double>(seed >> 8) / 8388608.0 - 1.0);
    };
    const double pi = 3.14159265358979323846;
    for (std::int64_t f = 0; f < frames; ++f) {
        const double t = static_cast<double>(f) / rate;
        const std::int64_t in_beat = f % beat;
        const auto b = f / beat;
        const double tb = static_cast<double>(in_beat) / rate;
        const double accent = b % 4 == 0 ? 0.9 : 0.6;
        double v = accent * std::exp(-tb * 9.0) * std::sin(2.0 * pi * (55.0 + 60.0 * std::exp(-tb * 30.0)) * tb);
        const std::int64_t half = beat / 2;
        if (in_beat >= half) {
            const double th = static_cast<double>(in_beat - half) / rate;
            v += 0.35 * std::exp(-th * 40.0) * noise();
        }
        v += 0.08 * std::sin(2.0 * pi * 220.0 * t);
        l[static_cast<std::size_t>(f)] = demo.channels ? 0.0f : static_cast<float>(v); // issue #295: L silent
        r[static_cast<std::size_t>(f)] = static_cast<float>(v * 0.9 + 0.03 * std::sin(2.0 * pi * 330.0 * t));
    }
    z.source = engine::Sample::make_stereo(rate, l, r);
    z.sample = z.source;
    if (demo.channels) {
        z.shape.channels = engine::SoundChannels::right;
    }
    z.shape.mode = engine::TimeMode::bars;
    z.shape.tempo_bpm = 120.0;
    z.shape.beats_per_bar = 4;
    z.shape.start = beat / 2;
    z.shape.end = frames - beat / 2;
    if (demo.trim) {
        z.shape.start = beat * 4;
        z.shape.end = beat * 14;
    }
    z.shape.bars = static_cast<double>(z.shape.end - z.shape.start) / static_cast<double>(beat * 4);
    if (demo.tempo) {
        // Issue #189: TEMPO is BARS-less (KEEP PITCH in its place); SPEED 1
        // is the same sound.
        z.shape.mode = engine::TimeMode::speed;
        z.shape.speed = 1.0;
    }
    if (demo.stretch) {
        z.shape.keep_pitch = true;
        z.shape.bars = 4.0; // 3.75 bars of sound: stretched x1.067
    }
    if (demo.warp) {
        // Issue #191: 4 bars (16 beats), 32 markers spread over S..E, each on
        // the 1/16 nearest its uniform place.
        z.shape.keep_pitch = true;
        z.shape.bars = 4.0;
        std::vector<engine::WarpMarker> w;
        const auto span = static_cast<double>(z.shape.end - z.shape.start);
        for (int j = 1; j <= 32; ++j) {
            const double u = static_cast<double>(j) / 33.0;
            w.push_back({z.shape.start + static_cast<std::int64_t>(std::llround(u * span)),
                         std::round(u * 16.0 * 4.0) / 4.0});
        }
        z.shape.warp.set_markers(w);
    }
    z.amp.attack_seconds = 0.08;
    z.amp.decay_seconds = 0.6;
    z.amp.sustain_level = 0.6f;
    z.amp.release_seconds = 1.2;
    if (demo.cut) {
        // ADR 0134: a slow swell whose decay ends past E (D and R dim), its
        // release cut off.
        z.amp.attack_seconds = 2.0;
        z.amp.decay_seconds = 5.7;
        z.amp.sustain_level = 0.5f;
        z.amp.release_seconds = 3.0;
    }
    z.direction = demo.direction;
    z.b_direction = demo.direction; // issue #442: both sounds, as before
    if (demo.tape) {
        z.tape.on = true;
        z.tape.mode = engine::TapeMode::resume;
        z.tape.rewind_seconds = 2.0;
        z.tape_b = z.tape; // issue #443: B's the same
    }
    if (demo.filter) {
        z.filter.type = engine::FilterType::low_pass;
        z.filter.cutoff_hz = 1200.0;
        z.filter.resonance = 0.3f;
        z.filter.env_octaves = 2.0;
        z.filter.key = demo.filter_key; // issue #440: KEY at +12 ST
        z.filter.key_offset = demo.filter_key ? 12.0 : 0.0;
    }
    if (demo.filter_env) {
        // A plucked sweep against the amp's slower shape.
        z.filter.envelope = {0.01, 1.4, 0.25f, 0.5};
        z.filter.env_velocity = 0.5f;
        z.filter.env_octaves = 4.0;
    }
    if (demo.pitch_env) {
        // Issue #334: a kick's drop, two octaves over 80 ms.
        z.pitch_env.semitones = 24.0;
        z.pitch_env.decay_seconds = 0.08;
    }
    if (demo.fm) {
        // Issue #171: a bell-like index that falls to a low hold.
        z.fm.ratio = 3.5;
        z.fm.amount = 2.0;
        z.fm.feedback = 0.2;
        z.fm.envelope = {0.002, 2.4, 0.15f, 0.8};
        z.fm.env_velocity = 0.4f;
    }
    if (demo.loop) {
        z.loop.on = true;
        z.loop.start = beat * 12;
        z.loop.end = z.shape.end;
    }
    if (demo.b) {
        // B: a 6 s pad swelling in and out, mono, shaped in SECONDS (ZERO-X).
        const auto bf = static_cast<std::int64_t>(std::llround(rate * 6.0));
        std::vector<float> m(static_cast<std::size_t>(bf));
        for (std::int64_t f = 0; f < bf; ++f) {
            const double t = static_cast<double>(f) / rate;
            const double env = std::sin(pi * t / 6.0);
            m[static_cast<std::size_t>(f)] = static_cast<float>(
                0.5 * env * (std::sin(2.0 * pi * 110.0 * t) + 0.5 * std::sin(2.0 * pi * 164.8 * t) *
                                                                   (0.6 + 0.4 * std::sin(2.0 * pi * 0.7 * t))));
        }
        z.b.source = engine::Sample::make_mono(rate, m);
        z.b.sample = z.b.source;
        z.b.shape.mode = engine::TimeMode::seconds;
        z.b.shape.start = static_cast<std::int64_t>(std::llround(rate * 0.3));
        z.b.shape.end = static_cast<std::int64_t>(std::llround(rate * 5.4));
        z.b.shape.seconds = 5.1;
        z.b.shape.tempo_bpm = 120.0;
        z.balance = 0.4f;
    }
    if (demo.osc) {
        // Issue #169: A an oscillator (B a SQUARE one with "oscab").
        z = with_osc(z, engine::SoundSlot::a);
        z.osc.wave = engine::OscWave::saw;
        z.osc.oct = 1;
        z.osc.cents = -5.0;
        if (demo.b) {
            z = with_osc(z, engine::SoundSlot::b);
            z.b.osc.wave = engine::OscWave::square;
        }
        z.loop.on = false;
    }
    if (demo.speech) {
        // Issue #353.
        z = with_speech(z, engine::SoundSlot::a);
        auto s = z.speech->settings();
        s.text = "Hello world, this is the machine singing tonight";
        if (demo.speech_ja) { // kana, and kanji, which asks for kana
            s.language = "ja";
            s.text = "\xe3\x81\x93\xe3\x82\x93\xe3\x81\xab\xe3\x81\xa1\xe3\x81\xaf \xe3\x82\xbb\xe3\x82\xab\xe3\x82\xa4 \xe4\xb8\x96\xe7\x95\x8c";
        }
        s.mode = demo.robot   ? engine::SpeechMode::robot
                 : demo.world ? engine::SpeechMode::world // issue #431
                              : engine::SpeechMode::tune;
        z.speech = engine::SpeechSound::make(s);
        if (demo.robot) {
            z = with_osc(z, engine::SoundSlot::b);
            z.b.osc.wave = engine::OscWave::saw;
        } else if (demo.b) {
            z = with_speech(z, engine::SoundSlot::b);
            s.text = "And one more time";
            s.voice = "classic/slate";
            z.b.speech = engine::SpeechSound::make(s);
        }
        z.loop.on = false;
    }
    if (demo.keymap) {
        // Issue #199: 30 ranges of 3 keys from A-1 (21), 4 velocity layers:
        // 120 zones, each a short tone of its own pitch.
        std::vector<engine::KeymapZone> zones;
        for (int range = 0; range < 30; ++range) {
            const int lo = 21 + range * 3;
            const double hz = 440.0 * std::pow(2.0, (lo + 1 - 69) / 12.0);
            const auto tone = static_cast<std::int64_t>(std::llround(rate * 0.25));
            std::vector<float> wave(static_cast<std::size_t>(tone));
            for (std::int64_t f = 0; f < tone; ++f) {
                const double t = static_cast<double>(f) / rate;
                wave[static_cast<std::size_t>(f)] =
                    static_cast<float>(0.4 * std::exp(-6.0 * t) * std::sin(2.0 * pi * hz * t));
            }
            const auto sample = engine::Sample::make_mono(rate, wave);
            for (int v = 0; v < 4; ++v) {
                engine::KeymapZone k;
                k.sample = sample;
                k.key_lo = static_cast<std::uint8_t>(lo);
                k.key_hi = static_cast<std::uint8_t>(std::min(127, lo + 2));
                k.root_key = static_cast<std::uint8_t>(lo + 1);
                k.vel_lo = static_cast<std::uint8_t>(1 + v * 32);
                k.vel_hi = static_cast<std::uint8_t>(std::min(127, 32 + v * 32));
                k.gain_db = -6.0 + 2.0 * v;
                zones.push_back(std::move(k));
            }
        }
        engine::SamplerSound s;
        s.keymap = engine::Keymap::make(std::move(zones));
        engine::set_sound(z, engine::SoundSlot::a, s);
        z.shape_readout = engine::ShapeReadout{};
        z.loop.on = false;
    }
    if (demo.slices) {
        // Issue #185: EQUAL 32 over S..E.
        engine::SliceSettings settings;
        settings.mode = engine::SliceMode::equal;
        settings.equal_parts = 32;
        const auto markers = engine::detect_slices(*z.source, z.shape.start, z.shape.end, settings);
        z.slices.play = engine::PlayMode::slices;
        z.slices.set_markers(markers);
    }
    return z;
}

void demo_shape_state(ViewState& state, const ShapeDemo& demo, const engine::SamplerZone& zone, std::size_t track,
                      double now_ms)
{
    auto& p = state.playheads;
    p.count = 0;
    if (!demo.playheads) {
        return;
    }
    const ShapeSound a = shape_sound(zone, engine::SoundSlot::a);
    if (a.is_speech()) {
        // Issue #353: a note in the third syllable of A, once it is rendered.
        const auto* r = a.speech->render_of(a.speech->settings().text);
        if (r != nullptr && r->speech->syllables().size() > 2) {
            p.count = 1;
            p.shown[0] = {};
            p.shown[0].position = static_cast<double>(r->speech->syllables()[2].vowel_start);
            p.shown[0].track = static_cast<std::uint8_t>(track);
            p.shown[0].note = 60;
        }
        return;
    }
    if (!a.present || a.readout.frames <= 0) {
        return;
    }
    const auto shaped = static_cast<double>(a.readout.frames);
    const double t = now_ms / 1000.0 * a.rate;
    const auto add = [&](double pos, std::uint8_t note, bool rev, bool b) {
        if (p.count >= p.shown.size()) {
            return;
        }
        Playhead& h = p.shown[p.count++];
        h = {};
        h.position = pos;
        h.slot = static_cast<std::uint16_t>(p.count);
        h.track = static_cast<std::uint8_t>(track);
        h.note = note;
        h.reverse = rev;
        h.b = b;
        if (demo.tape) {
            // Tape left (issue #83): each note has used some of its tape.
            const double left = engine::tape_of(zone, b ? engine::SoundSlot::b : engine::SoundSlot::a).length_seconds *
                                (p.count == 1 ? 0.62 : 0.24);
            h.tape_left_ms = static_cast<std::uint16_t>(left * 1000.0);
        }
    };
    if (a.slicing && a.markers.size() > 9) {
        // Issue #185: slices 3 and 10 (D3, A3), each over its own frames.
        for (const std::size_t k : {std::size_t{2}, std::size_t{9}}) {
            const double from = static_cast<double>(a.markers[k] - a.start);
            const double to = static_cast<double>((k + 1 < a.markers.size() ? a.markers[k + 1] : a.end) - a.start);
            const double scale = shaped / static_cast<double>(std::max<std::int64_t>(1, a.end - a.start));
            add((from + std::fmod(t, std::max(1.0, to - from))) * scale,
                static_cast<std::uint8_t>(engine::slice_base_key + k), false, false);
        }
        return;
    }
    // The loop in shaped frames (speed 1 here: shaped = source - S).
    const double ls = static_cast<double>(a.loop_start - a.start);
    const double le = static_cast<double>(a.loop_end - a.start);
    const double len = std::max(1.0, le - ls);
    if (demo.direction == engine::PlayDirection::ping_pong && a.loop_on) {
        const double u = std::fmod(t, 2.0 * len);
        add(ls + (u < len ? u : 2.0 * len - u), 60, u >= len, false);
        const double w = std::fmod(t + len * 0.8, 2.0 * len);
        add(ls + (w < len ? w : 2.0 * len - w), 67, w >= len, false);
        return;
    }
    if (demo.direction == engine::PlayDirection::reverse) {
        add(shaped - std::fmod(t, shaped), 60, true, false);
        add(shaped - std::fmod(t + shaped * 0.4, shaped), 64, true, false);
        return;
    }
    if (a.loop_on) {
        add(ls + std::fmod(t, len), 60, false, false);
        add(ls + std::fmod(t + len * 0.45, len), 67, false, false);
        return;
    }
    add(std::fmod(t, shaped), 60, false, false);
    add(std::fmod(t + shaped * 0.35, shaped), 67, false, false);
    if (demo.b) {
        const ShapeSound b = shape_sound(zone, engine::SoundSlot::b);
        if (b.present && b.readout.frames > 0) {
            const auto bs = static_cast<double>(b.readout.frames);
            add(std::fmod(t, bs), 60, false, true);
            add(std::fmod(t + bs * 0.35, bs), 67, false, true);
        }
    }
}

} // namespace pun::ui

namespace pun::ui {

WaveView demo_shape_view(const ShapeDemo& demo, const ShapeSound& sound, double now_ms) noexcept
{
    const double e = static_cast<double>(sound.end);
    switch (demo.view) {
    case ShapeDemo::View::whole: return whole_view(sound.frames);
    case ShapeDemo::View::zoom:
        // On E, a 16th of the sound wide (half a second of the 8 s demo).
        return view_around(sound.frames, e, static_cast<double>(sound.frames) / 16.0);
    case ShapeDemo::View::zooming: {
        // In and out about E: a 6 s cycle from the fit to near the deepest.
        const double pi = 3.14159265358979323846;
        const double u = 0.5 - 0.5 * std::cos(2.0 * pi * now_ms / 6000.0);
        const WaveView fit = fit_view(sound);
        const double span = fit.span() * std::pow(min_view_span(sound.frames) * 4.0 / fit.span(), u);
        const double centre = (fit.from + fit.to) * 0.5 + (e - (fit.from + fit.to) * 0.5) * u;
        return view_around(sound.frames, centre, span);
    }
    case ShapeDemo::View::fit: break;
    }
    return fit_view(sound);
}

} // namespace pun::ui
