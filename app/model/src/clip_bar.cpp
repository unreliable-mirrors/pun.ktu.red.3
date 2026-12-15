// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/clip_bar.hpp>

#include <pun/engine/add_last.hpp>

#include <pun/ui/controls.hpp>
#include <pun/ui/note_name.hpp>
#include <pun/ui/view_state.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numeric>

namespace pun::ui {

namespace {

using engine::ClipContents;
using engine::ClipNote;
using engine::StepLength;

constexpr std::string_view mid_dot = "\xc2\xb7"; // middle dot

std::string plural(std::uint32_t n, std::string_view one, std::string_view many)
{
    return std::to_string(n) + " " + std::string(n == 1 ? one : many);
}

// A bar of the meter in ticks (ADR 0323; 0 reads as 4/4).
constexpr engine::ClipTick bar_ticks(std::uint32_t beats_per_bar) noexcept
{
    return (beats_per_bar == 0 ? engine::clip_beats_per_bar : beats_per_bar) * engine::ticks_per_beat;
}

// The compact grid (1280, 1366): narrower labels and gaps so 16 cells keep
// 44 px; the full one (0056's 66 px cells, 80 px labels).
struct GridMetrics {
    int label = 80;
    int beat_gap = 14;
    int step_gap = 4;
};
constexpr GridMetrics full_metrics{80, 14, 4};
constexpr GridMetrics compact_metrics{48, 6, 2};

int gaps_total(std::size_t cells, const GridMetrics& m)
{
    const std::size_t per_beat = cells == 12 ? 3 : 4;
    int total = 0;
    for (std::size_t i = 1; i < cells; ++i) {
        total += i % per_beat == 0 ? m.beat_gap : m.step_gap;
    }
    return total;
}

// The grid width 16 cells of 44 px need with the compact metrics.
int compact_grid_width()
{
    return compact_metrics.label + clip_bar::tile_gap + 16 * min_target_px + gaps_total(16, compact_metrics);
}

} // namespace

std::size_t cells_per_page(StepLength step) noexcept
{
    return engine::is_triplet(step) ? 12 : 16;
}

std::uint32_t page_count(const ClipContents& contents) noexcept
{
    const auto cells = static_cast<std::uint32_t>(cells_per_page(contents.step));
    const std::uint32_t steps = engine::step_count(contents);
    return std::max<std::uint32_t>(1, (steps + cells - 1) / cells);
}

std::uint32_t page_of_step(StepLength step, std::uint32_t clip_step) noexcept
{
    return clip_step / static_cast<std::uint32_t>(cells_per_page(step));
}

std::uint32_t half_page(StepLength step) noexcept
{
    return static_cast<std::uint32_t>(cells_per_page(step) / 2);
}

std::uint32_t view_count(const ClipContents& contents) noexcept
{
    const auto cells = static_cast<std::uint32_t>(cells_per_page(contents.step));
    const std::uint32_t half = half_page(contents.step);
    const std::uint32_t steps = engine::step_count(contents);
    return steps <= cells ? 1 : (steps - cells + half - 1) / half + 1;
}

std::uint32_t view_of_step(const ClipContents& contents, std::uint32_t clip_step) noexcept
{
    return std::min(clip_step / half_page(contents.step), view_count(contents) - 1);
}

std::uint32_t view_first_step(StepLength step, std::uint32_t view) noexcept
{
    return view * half_page(step);
}

std::string view_bars(const ClipContents& contents, std::uint32_t view, std::uint32_t beats_per_bar)
{
    const engine::ClipTick t = engine::ticks_per_step(contents.step);
    const engine::ClipTick bar = bar_ticks(beats_per_bar);
    const std::uint32_t steps = engine::step_count(contents);
    const std::uint32_t first = view_first_step(contents.step, view);
    const std::uint32_t end = std::min<std::uint32_t>(first + static_cast<std::uint32_t>(cells_per_page(contents.step)),
                                                      std::max<std::uint32_t>(steps, first + 1));
    const auto at = [&](std::uint32_t s) {
        const engine::ClipTick ticks = s * t;
        return std::to_string(ticks / bar + 1) + "." + std::to_string((ticks % bar) / engine::ticks_per_beat + 1);
    };
    const std::string a = at(first);
    const std::string b = at(end - 1);
    return a == b ? "BAR " + a : "BARS " + a + "\xe2\x80\x93" + b;
}

// ---------------------------------------------------------------------------
// Layout

int cell_gap(std::size_t i, std::size_t cells, bool compact) noexcept
{
    if (i == 0) {
        return 0;
    }
    const GridMetrics& m = compact ? compact_metrics : full_metrics;
    const std::size_t per_beat = cells == 12 ? 3 : 4;
    return i % per_beat == 0 ? m.beat_gap : m.step_gap;
}

int ClipBarLayout::cell_x(std::size_t i) const noexcept
{
    const bool compact = label_w < full_metrics.label;
    int x = cells_x;
    for (std::size_t k = 1; k <= i; ++k) {
        x += cell_w + cell_gap(k, cells, compact);
    }
    return x;
}

Rect ClipBarLayout::cell(std::size_t row, std::size_t i) const noexcept
{
    return {cell_x(i), row_y + static_cast<int>(row) * (clip_bar::row_height + clip_bar::row_gap), cell_w,
            clip_bar::row_height};
}

Rect ClipBarLayout::label(std::size_t row) const noexcept
{
    return {label_x, row_y + static_cast<int>(row) * (clip_bar::row_height + clip_bar::row_gap), label_w,
            clip_bar::row_height};
}

Rect ClipBarLayout::lane_cell(std::size_t i) const noexcept
{
    return {cell_x(i), lane.y, cell_w, lane.h};
}

std::optional<std::pair<std::size_t, std::size_t>> ClipBarLayout::cell_at(int x, int y) const noexcept
{
    if (rows == 0 || y < row_y) {
        return std::nullopt;
    }
    const int pitch = clip_bar::row_height + clip_bar::row_gap;
    const auto row = static_cast<std::size_t>((y - row_y) / pitch);
    if (row >= rows || (y - row_y) % pitch >= clip_bar::row_height) {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < cells; ++i) {
        const int cx = cell_x(i);
        if (x >= cx && x < cx + cell_w) {
            return std::make_pair(row, i);
        }
    }
    return std::nullopt;
}

ClipBarLayout layout_clip_bar(int width, BottomHeight height, std::size_t cells, bool lane, bool text) noexcept
{
    using namespace clip_bar;
    ClipBarLayout l;
    l.height = height;
    l.cells = cells == 12 ? 12 : 16;
    const int h = static_cast<int>(height);
    const int inner = h - 2 * pad;

    if (height == BottomHeight::folded) {
        // 64: name, overview lane, HUM, REC, + ADD LAST, HEIGHT.
        const int name_w = std::clamp(static_cast<int>(std::lround(width * 0.12)), 136, 220);
        l.name = {pad, pad, name_w, inner};
        l.height_tile = {width - pad - 72, pad, 72, inner};
        l.add_last = {l.height_tile.x - tile_gap - 120, pad, 120, inner};
        l.rec = {l.add_last.x - tile_gap - 88, pad, 88, inner};
        l.add_last_len = {l.rec.x, pad, l.add_last.right() - l.rec.x, inner}; // issue #372
        l.hum = {l.rec.x - tile_gap - 72, pad, 72, inner};
        const int ox = l.name.right() + gap;
        l.overview = {ox, pad, std::max(0, l.hum.x - gap - ox), inner};
        return l;
    }

    // The side panels get what the grid leaves: 0056's 264 / 258 px at 1920,
    // narrower where 16 cells of 44 px need the room.
    const int side = width - 2 * pad - 2 * gap - compact_grid_width();
    int left = 264;
    int right = 258;
    if (side < left + right) {
        left = std::max(144, side * 264 / (264 + 258));
        right = std::max(128, side - left);
    }
    const int x0 = pad;
    const int y0 = pad;

    // The clip panel.
    l.name = {x0, y0, left, 52};
    const int third = (left - 2 * tile_gap) / 3;
    const int row_b = y0 + inner - min_target_px;
    const int row_a = row_b - tile_gap - min_target_px;
    l.share = {x0, row_a, third, min_target_px};
    l.launch_q = {x0 + third + tile_gap, row_a, third, min_target_px};
    l.hum = {x0 + 2 * (third + tile_gap), row_a, left - 2 * (third + tile_gap), min_target_px};
    l.new_clip = {x0, row_b, third, min_target_px};
    l.keep = {x0 + third + tile_gap, row_b, third, min_target_px};
    l.recent = {x0 + 2 * (third + tile_gap), row_b, left - 2 * (third + tile_gap), min_target_px};
    l.info = {x0, l.name.bottom() + tile_gap, left, std::max(0, row_a - tile_gap - (l.name.bottom() + tile_gap))};

    if (text) { // issue #354
        l.text = {x0, row_a - tile_gap - min_target_px, left, min_target_px};
        int info_end = l.text.y - 2;
        if (height == BottomHeight::grown) {
            l.text_line = {x0, l.text.y - tile_gap - text_line_h, left, text_line_h};
            info_end = l.text_line.y - tile_gap;
        }
        l.info.h = std::max(text_info_h, info_end - l.info.y);
    }

    // The right panel, from the bottom: LANE (400), UNDO | REDO, MODE |
    // INPUT Q, the undo line, then REC | + ADD LAST.
    const int rx = width - pad - right;
    const int rhalf = (right - tile_gap) / 2;
    int y = y0 + inner;
    if (height == BottomHeight::grown) {
        y -= min_target_px;
        l.lane_toggle = {rx, y, right, min_target_px};
        y -= tile_gap;
    }
    y -= min_target_px;
    l.undo = {rx, y, rhalf, min_target_px};
    l.redo = {rx + rhalf + tile_gap, y, right - rhalf - tile_gap, min_target_px};
    y -= tile_gap + min_target_px;
    l.mode = {rx, y, rhalf, min_target_px};
    l.input_q = {rx + rhalf + tile_gap, y, right - rhalf - tile_gap, min_target_px};
    y -= tile_gap + undo_line_height;
    l.undo_line = {rx, y, right, undo_line_height};
    y -= tile_gap;
    l.rec = {rx, y0, rhalf, std::max(min_target_px, y - y0)};
    l.add_last = {rx + rhalf + tile_gap, y0, right - rhalf - tile_gap, l.rec.h};
    l.add_last_len = {rx, y0, right, l.rec.h}; // issue #372

    // The grid.
    const int gx = x0 + left + gap;
    const int gw = rx - gap - gx;
    l.grid = {gx, y0, gw, inner};
    // The page readout ("BARS 2.3–4.2", ADR 0190) is two tiles wide.
    const int tile_w = (gw - static_cast<int>(clip_header_tiles - 1) * tile_gap) / static_cast<int>(clip_header_tiles + 1);
    int tx = gx;
    for (std::size_t i = 0; i < clip_header_tiles; ++i) {
        const int w = i == static_cast<std::size_t>(ClipHeaderTile::page) ? 2 * tile_w + tile_gap : tile_w;
        const int tw = i + 1 == clip_header_tiles ? gx + gw - tx : w;
        l.header[i] = {tx, y0, tw, header_height};
        tx += w + tile_gap;
    }
    if (text) {
        const int line_w = std::clamp(gw * 3 / 10, 220, 320);
        l.text_done = {gx + gw - text_done_w, y0, text_done_w, header_height};
        l.text_field_line = {l.text_done.x - tile_gap - line_w, y0, line_w, header_height};
        l.text_field = {gx, y0, l.text_field_line.x - tile_gap - gx, header_height};
    }
    const GridMetrics* m = &full_metrics;
    const int cmax = l.cells == 12 ? triplet_cell_max : cell_max;
    int cw = (gw - m->label - tile_gap - gaps_total(l.cells, *m)) / static_cast<int>(l.cells);
    if (cw < 56) {
        m = &compact_metrics;
        cw = (gw - m->label - tile_gap - gaps_total(l.cells, *m)) / static_cast<int>(l.cells);
    }
    l.cell_w = std::clamp(cw, 1, cmax);
    l.label_x = gx;
    l.label_w = m->label;
    l.cells_x = gx + m->label + tile_gap;
    l.ruler = {l.cells_x, y0 + header_height + tile_gap, gx + gw - l.cells_x, ruler_height};
    l.row_y = l.ruler.bottom() + tile_gap;
    int rows_space = y0 + inner - l.row_y;
    const bool with_lane = height == BottomHeight::grown && lane;
    if (with_lane) {
        rows_space -= lane_height + row_gap;
    }
    l.rows = std::min<std::size_t>(max_rows, static_cast<std::size_t>(std::max(0, (rows_space + row_gap) / (row_height + row_gap))));
    if (with_lane) {
        l.lane = {gx, l.row_y + static_cast<int>(l.rows) * (row_height + row_gap), gw, lane_height};
    }
    return l;
}

// ---------------------------------------------------------------------------
// Rows

std::string_view rows_mode_name(RowsMode mode) noexcept
{
    switch (mode) {
    case RowsMode::used: return "USED";
    case RowsMode::scale: return "SCALE";
    case RowsMode::keys: return "KEYS";
    }
    return "USED";
}

std::vector<ClipRow> clip_rows(const ClipContents& contents, RowsMode mode, std::uint8_t root,
                               const std::vector<ClipNote>& heard)
{
    std::vector<ClipRow> rows;
    switch (mode) {
    case RowsMode::used: {
        const std::vector<std::uint8_t> used = engine::row_pitches(contents);
        std::vector<std::uint8_t> all = used;
        for (const ClipNote& n : heard) {
            all.push_back(n.pitch);
        }
        std::sort(all.begin(), all.end(), std::greater<>());
        all.erase(std::unique(all.begin(), all.end()), all.end());
        for (const std::uint8_t p : all) {
            rows.push_back({p, false, std::find(used.begin(), used.end(), p) == used.end()});
        }
        const int top = all.empty() ? 60 : std::min(127, all.front() + 1);
        rows.push_back({static_cast<std::uint8_t>(top), true, false});
        break;
    }
    case RowsMode::scale: {
        static constexpr std::array<int, 7> major{0, 2, 4, 5, 7, 9, 11};
        for (int p = std::min(127, root + 24); p >= root; --p) {
            const int degree = (p - root) % 12;
            if (std::find(major.begin(), major.end(), degree) != major.end()) {
                rows.push_back({static_cast<std::uint8_t>(p), false, false});
            }
        }
        break;
    }
    case RowsMode::keys:
        for (int p = 127; p >= 0; --p) {
            rows.push_back({static_cast<std::uint8_t>(p), false, false});
        }
        break;
    }
    return rows;
}

std::size_t initial_row_offset(const std::vector<ClipRow>& rows, RowsMode mode, std::uint8_t root) noexcept
{
    if (mode != RowsMode::keys) {
        return 0;
    }
    const int top = std::min(127, root - root % 12 + 11); // the root's octave, B at the top
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].pitch == top) {
            return i;
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// Cells

std::vector<StepLook> row_cells(const ClipContents& contents, const ClipRow& row, std::uint32_t first_step,
                                std::size_t cells, const std::vector<ClipNote>& heard,
                                std::optional<std::uint32_t> playhead, bool sounding)
{
    std::vector<StepLook> out(cells);
    const std::uint32_t count = engine::step_count(contents);
    const engine::ClipTick t = engine::ticks_per_step(contents.step);
    std::vector<engine::StepCell> steps;
    if (!row.plus) {
        steps = engine::row_steps(contents, row.pitch);
    }
    for (std::size_t i = 0; i < cells; ++i) {
        const std::uint32_t s = first_step + static_cast<std::uint32_t>(i);
        StepLook& c = out[i];
        c.dashed_row = row.plus;
        if (s >= count) {
            c.kind = StepKind::past_end;
            continue;
        }
        c.playhead = playhead && *playhead == s;
        if (row.plus) {
            continue;
        }
        const engine::StepCell& sc = steps[s];
        switch (sc.kind) {
        case engine::StepCellKind::start: c.kind = StepKind::start; break;
        case engine::StepCellKind::tie: c.kind = StepKind::tie; break;
        case engine::StepCellKind::off: c.kind = StepKind::off; break;
        }
        c.velocity = sc.velocity;
        c.accent = sc.accent;
        c.on_grid = sc.on_grid;
        if (c.kind == StepKind::off) {
            for (const ClipNote& n : heard) {
                if (n.pitch == row.pitch && n.start / t == s) {
                    c.kind = StepKind::heard;
                    c.velocity = n.velocity;
                    break;
                }
            }
        }
        c.sounding = c.playhead && sounding && (c.kind == StepKind::start || c.kind == StepKind::tie);
    }
    const std::uint32_t next = first_step + static_cast<std::uint32_t>(cells);
    const bool continues_right = cells > 0 && !row.plus && next < count &&
                                 steps[next].kind == engine::StepCellKind::tie &&
                                 (out.back().kind == StepKind::start || out.back().kind == StepKind::tie);
    mark_runs(out, continues_right);
    return out;
}

void mark_runs(std::vector<StepLook>& cells, bool continues_right) noexcept
{
    const auto note = [](const StepLook& c) { return c.kind == StepKind::start || c.kind == StepKind::tie; };
    const std::size_t n = cells.size();
    for (std::size_t i = 0; i < n; ++i) {
        StepLook& c = cells[i];
        c.run = RunPlace::none;
        c.open_left = false;
        c.open_right = false;
        if (!note(c)) {
            continue;
        }
        c.open_left = i == 0 && c.kind == StepKind::tie;
        c.open_right = i + 1 == n && continues_right;
        const bool left = c.kind == StepKind::tie && (i == 0 || note(cells[i - 1]));
        const bool right = i + 1 < n ? cells[i + 1].kind == StepKind::tie : continues_right;
        c.run = left ? (right ? RunPlace::middle : RunPlace::end) : (right ? RunPlace::start : RunPlace::alone);
    }
    // A sounding note lights its whole run.
    for (std::size_t i = 0; i < n;) {
        if (cells[i].run == RunPlace::none) {
            ++i;
            continue;
        }
        std::size_t j = i;
        bool lit = cells[j].sounding;
        while (joined_right(cells[j].run) && j + 1 < n) {
            ++j;
            lit = lit || cells[j].sounding;
        }
        for (std::size_t k = i; k <= j; ++k) {
            cells[k].sounding = lit;
        }
        i = j + 1;
    }
}

std::optional<std::uint32_t> note_start_step(const ClipContents& contents, std::uint8_t pitch, std::uint32_t step)
{
    const std::vector<engine::StepCell> steps = engine::row_steps(contents, pitch);
    if (step >= steps.size() || steps[step].kind == engine::StepCellKind::off) {
        return std::nullopt;
    }
    std::uint32_t s = step;
    while (s > 0 && steps[s].kind == engine::StepCellKind::tie) {
        --s;
    }
    return steps[s].kind == engine::StepCellKind::start ? std::optional<std::uint32_t>(s) : std::nullopt;
}

std::uint8_t step_velocity(const ClipContents& contents, std::uint8_t pitch, std::uint32_t step)
{
    const engine::ClipTick t = engine::ticks_per_step(contents.step);
    for (const ClipNote& n : contents.notes) {
        if (n.pitch == pitch && n.start / t == step) {
            return n.velocity;
        }
    }
    return 0;
}

std::vector<std::uint8_t> overview_lane(const ClipContents& contents)
{
    const std::uint32_t count = engine::step_count(contents);
    const engine::ClipTick t = engine::ticks_per_step(contents.step);
    std::vector<std::uint8_t> lane(count, 0);
    for (const ClipNote& n : contents.notes) {
        const std::uint32_t first = n.start / t;
        if (first < count) {
            lane[first] = std::max(lane[first], n.velocity);
        }
        for (std::uint32_t s = first + 1; s < count && static_cast<engine::ClipTick>(s) * t < n.end(); ++s) {
            lane[s] = std::max<std::uint8_t>(lane[s], 1);
        }
    }
    return lane;
}

CellDrag::Axis CellDrag::decide(float dx, float dy) noexcept
{
    if (axis == Axis::none && (std::abs(dx) >= decide_px || std::abs(dy) >= decide_px)) {
        axis = std::abs(dx) >= std::abs(dy) ? Axis::length : Axis::velocity;
    }
    return axis;
}

std::uint32_t CellDrag::length_for(int steps) const noexcept
{
    return static_cast<std::uint32_t>(std::max(1, static_cast<int>(first_length) + steps));
}

std::uint32_t CellDrag::length_at(std::uint32_t step, std::uint32_t clip_steps) const noexcept
{
    const std::uint32_t len = length_for(static_cast<int>(step) - static_cast<int>(grab_step));
    const std::uint32_t room = clip_steps > start_step ? clip_steps - start_step : 1;
    return std::min(len, room);
}

int EdgeHold::update(int edge, double now_ms) noexcept
{
    if (edge != edge_) {
        edge_ = edge;
        since_ms_ = now_ms;
        return 0;
    }
    if (edge_ == 0 || now_ms - since_ms_ < hold_ms) {
        return 0;
    }
    since_ms_ = now_ms;
    return edge_;
}

std::uint8_t CellDrag::velocity_for(float dy) const noexcept
{
    const float v = static_cast<float>(first_velocity) - dy * 127.0f / velocity_px;
    return static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(v)), 1, 127));
}

std::uint8_t CellDrag::move_velocity(float dy) noexcept
{
    shown_ = velocity_for(dy);
    return shown_;
}

std::optional<std::uint8_t> CellDrag::tag_velocity() const noexcept
{
    if (axis != Axis::velocity || shown_ == 0) {
        return std::nullopt;
    }
    return shown_;
}

std::string velocity_tag_text(std::uint8_t velocity)
{
    return "VEL " + std::to_string(std::clamp<int>(velocity, 1, 127));
}

VelocityTag velocity_tag(const ClipBarLayout& layout, Rect cell, std::uint8_t velocity)
{
    using namespace clip_bar;
    VelocityTag t;
    t.text = velocity_tag_text(velocity);
    // The room: the grid's width, its rows and the lane (not the header).
    const int left = layout.grid.x;
    const int right = layout.grid.right();
    const int top = layout.row_y;
    const int bottom = std::max(top + tag_h, layout.grid.bottom());
    int x = cell.x + cell.w / 2 - tag_w / 2;
    x = std::max(left, std::min(x, right - tag_w));
    int y = cell.y - tag_gap - tag_h;
    if (y < top) {
        y = cell.bottom() + tag_gap; // no room above: below
    }
    y = std::max(top, std::min(y, bottom - tag_h));
    t.box = {x, y, tag_w, tag_h};
    return t;
}

// ---------------------------------------------------------------------------
// Text

std::string_view step_name(StepLength step) noexcept
{
    switch (step) {
    case StepLength::sixteenth: return "1/16";
    case StepLength::eighth: return "1/8";
    case StepLength::thirty_second: return "1/32";
    case StepLength::eighth_triplet: return "1/8T";
    case StepLength::sixteenth_triplet: return "1/16T";
    case StepLength::thirty_second_triplet: return "1/32T";
    case StepLength::quarter: return "1/4";
    case StepLength::half: return "1/2";
    case StepLength::bar: return "1 BAR";
    }
    return "1/16";
}

std::string_view quantize_name(engine::LaunchQuantize q) noexcept
{
    switch (q) {
    case engine::LaunchQuantize::project: return "GLOBAL";
    case engine::LaunchQuantize::bar: return "BAR";
    case engine::LaunchQuantize::beat: return "BEAT";
    case engine::LaunchQuantize::immediate: return "NOW";
    }
    return "GLOBAL";
}

engine::StepLength next_step(engine::StepLength step) noexcept
{
    for (std::size_t i = 0; i < step_cycle.size(); ++i) {
        if (step_cycle[i] == step) {
            return step_cycle[(i + 1) % step_cycle.size()];
        }
    }
    return step_cycle[0];
}

std::uint32_t next_length(std::uint32_t beats, std::uint32_t beats_per_bar) noexcept
{
    for (const std::uint32_t b : length_cycle) {
        const std::uint32_t next = engine::clip_beats_for_bars(b, beats_per_bar);
        if (next > beats) {
            return next;
        }
    }
    return engine::clip_beats_for_bars(length_cycle[0], beats_per_bar);
}

std::string length_text(std::uint32_t beats, std::uint32_t beats_per_bar)
{
    const std::uint32_t per_bar = beats_per_bar == 0 ? engine::clip_beats_per_bar : beats_per_bar;
    const std::uint32_t whole = beats / per_bar;
    const std::uint32_t part = beats % per_bar;
    const bool one = beats <= per_bar; // "1 BAR", "3/4 BAR"
    std::string s;
    if (part == 0) {
        s = std::to_string(whole);
    } else {
        const std::uint32_t d = std::gcd(part, per_bar);
        s = (whole > 0 ? std::to_string(whole) + " " : std::string()) + std::to_string(part / d) + "/" +
            std::to_string(per_bar / d);
    }
    return s + (one ? " BAR" : " BARS");
}

bool step_ends_bar(StepLength step, std::uint32_t clip_step, std::uint32_t beats_per_bar) noexcept
{
    const engine::ClipTick t = engine::ticks_per_step(step);
    const engine::ClipTick bar = bar_ticks(beats_per_bar);
    // A bar line at the step's end or inside it (a 1/2 or BAR step in 3/4).
    const engine::ClipTick from = static_cast<engine::ClipTick>(clip_step) * t;
    return (from + t) / bar != from / bar;
}

engine::LaunchQuantize next_quantize(engine::LaunchQuantize q) noexcept
{
    for (std::size_t i = 0; i < quantize_cycle.size(); ++i) {
        if (quantize_cycle[i] == q) {
            return quantize_cycle[(i + 1) % quantize_cycle.size()];
        }
    }
    return quantize_cycle[0];
}

std::string clip_info(const ClipContents& contents, std::uint32_t beats_per_bar)
{
    const std::string dot = " " + std::string(mid_dot) + " ";
    return length_text(contents.beats, beats_per_bar) + dot + std::string(step_name(contents.step)) + dot +
           plural(static_cast<std::uint32_t>(contents.notes.size()), "NOTE", "NOTES");
}

std::string step_position(StepLength step, std::uint32_t clip_step, std::uint32_t beats_per_bar)
{
    const engine::ClipTick t = engine::ticks_per_step(step);
    const engine::ClipTick ticks = clip_step * t;
    const engine::ClipTick bar = bar_ticks(beats_per_bar);
    std::string s = std::to_string(ticks / bar + 1) + "." + std::to_string((ticks % bar) / engine::ticks_per_beat + 1);
    if (t < engine::ticks_per_beat) {
        s += "." + std::to_string((ticks % engine::ticks_per_beat) / t + 1);
    }
    return s;
}

std::string edit_label(const engine::ClipEdit& e, StepLength step, std::uint32_t beats_per_bar)
{
    using K = engine::ClipEditKind;
    const std::string at = note_name(e.pitch) + " " + step_position(step, e.step, beats_per_bar);
    switch (e.kind) {
    case K::toggle_step: return "TAP " + at;
    case K::set_length: return "LENGTH " + at;
    case K::set_velocity: return "VEL " + at;
    case K::set_accent: return "ACCENT " + at;
    case K::add_row: return "+ ROW " + note_name(e.pitch);
    case K::clear_row: return "CLEAR ROW " + note_name(e.pitch);
    case K::double_length: return "\xc3\x97" "2";
    case K::shift: return e.amount < 0 ? "SHIFT \xe2\x97\x80" : "SHIFT \xe2\x96\xb6";
    case K::transpose: return std::string("TRANS ") + (e.amount > 0 ? "+" : "") + std::to_string(e.amount);
    case K::clear_all: return "CLEAR ALL";
    }
    return "EDIT";
}

std::string rec_state_text(bool armed, bool recording, bool stopping, std::uint32_t beats_left,
                           engine::RecordMode mode)
{
    const std::string dot = " " + std::string(mid_dot) + " ";
    if (stopping) {
        return "STOPPING" + dot + std::to_string(beats_left) + " TO GO";
    }
    if (recording) {
        return "REC" + dot + (mode == engine::RecordMode::replace ? "REPL" : "ODUB");
    }
    if (armed) {
        return "ARMED" + dot + std::to_string(beats_left) + " TO GO";
    }
    return "STARTS AT BAR LINE";
}

// ---------------------------------------------------------------------------
// ClipBarUi

void ClipBarUi::clip_changed(engine::ClipId clip) noexcept
{
    if (clip == clip_) {
        return;
    }
    clip_ = clip;
    offset_set_ = false;
    row_offset_ = 0;
    view_ = 0;
    plus_row_armed_ = false;
    clear_armed_ = false;
    disarm_row();
    lane_pitch_.reset();
}

void ClipBarUi::next_rows_mode() noexcept
{
    set_rows_mode(static_cast<RowsMode>((static_cast<std::size_t>(rows_mode_) + 1) % rows_mode_count));
}

void ClipBarUi::set_rows_mode(RowsMode mode) noexcept
{
    rows_mode_ = mode;
    offset_set_ = false;
    row_offset_ = 0;
    plus_row_armed_ = false;
}

void ClipBarUi::scroll_rows(int delta, std::size_t rows, std::size_t visible) noexcept
{
    const int max_offset = std::max(0, static_cast<int>(rows) - static_cast<int>(visible));
    row_offset_ = static_cast<std::size_t>(std::clamp(static_cast<int>(row_offset_) + delta, 0, max_offset));
    offset_set_ = true;
}

std::size_t ClipBarUi::clamp_offset(std::size_t rows, std::size_t visible) noexcept
{
    const std::size_t max_offset = rows > visible ? rows - visible : 0;
    row_offset_ = std::min(row_offset_, max_offset);
    return row_offset_;
}

void ClipBarUi::view_by(int delta, std::uint32_t views) noexcept
{
    follow_ = false;
    if (views == 0) {
        view_ = 0;
        return;
    }
    const int v = (static_cast<int>(std::min(view_, views - 1)) + delta) % static_cast<int>(views);
    view_ = static_cast<std::uint32_t>(v < 0 ? v + static_cast<int>(views) : v);
}

bool ClipBarUi::move_view(int delta, std::uint32_t views) noexcept
{
    const int last = static_cast<int>(views > 0 ? views - 1 : 0);
    const int v = std::clamp(static_cast<int>(view_) + delta, 0, last);
    if (v == static_cast<int>(view_)) {
        return false;
    }
    follow_ = false;
    view_ = static_cast<std::uint32_t>(v);
    return true;
}

void ClipBarUi::update_view(const ClipContents& contents, std::optional<std::uint32_t> playhead) noexcept
{
    const std::uint32_t views = view_count(contents);
    view_ = std::min(view_, views - 1);
    if (follow_ && playhead) {
        const std::uint32_t first = first_step(contents.step);
        const auto cells = static_cast<std::uint32_t>(cells_per_page(contents.step));
        if (*playhead < first || *playhead >= first + cells) {
            view_ = view_of_step(contents, *playhead);
        }
    }
}

bool ClipBarUi::tap_clear(double now_ms) noexcept
{
    if (!clear_armed_) {
        clear_armed_ = true;
        clear_armed_ms_ = now_ms;
        return false;
    }
    clear_armed_ = false;
    return true;
}

void ClipBarUi::update(double now_ms) noexcept
{
    if (clear_armed_ && now_ms - clear_armed_ms_ >= clear_timeout_ms) {
        clear_armed_ = false;
    }
    if (held_ && now_ms - held_->since_ms >= row_hold_ms) {
        row_armed_ = held_->pitch;
        armed_by_press_ = true;
        held_.reset();
    }
    if (add_last_held_ && now_ms - *add_last_held_ >= add_last_hold_ms) {
        add_last_open_ = true; // issue #372
        add_last_opened_by_press_ = true;
        add_last_held_.reset();
    }
}

void ClipBarUi::add_last_down(double now_ms) noexcept
{
    add_last_held_.reset();
    add_last_opened_by_press_ = false;
    if (!add_last_open_) {
        add_last_held_ = now_ms;
    }
}

ClipBarUi::AddLastTap ClipBarUi::add_last_up(bool tap) noexcept
{
    const bool opened_now = add_last_opened_by_press_;
    add_last_held_.reset();
    add_last_opened_by_press_ = false;
    if (opened_now || add_last_open_ || !tap) {
        return AddLastTap::none;
    }
    return AddLastTap::add;
}

std::optional<std::uint32_t> ClipBarUi::add_last_pick(bool tap, std::optional<std::uint32_t> bars) noexcept
{
    const bool opened_now = add_last_opened_by_press_;
    add_last_held_.reset();
    add_last_opened_by_press_ = false;
    if (!add_last_open_ || opened_now || !tap || !bars) {
        return std::nullopt;
    }
    add_last_open_ = false;
    return bars;
}

Rect add_last_length_cell(const Rect& area, std::size_t i) noexcept
{
    using clip_bar::tile_gap;
    const int n = static_cast<int>(engine::add_last_lengths.size());
    const int k = static_cast<int>(std::min(i, engine::add_last_lengths.size() - 1));
    const int x0 = area.x + (area.w + tile_gap) * k / n;
    const int x1 = area.x + (area.w + tile_gap) * (k + 1) / n - tile_gap;
    return {x0, area.y, std::max(0, x1 - x0), area.h};
}

std::optional<std::uint32_t> add_last_length_at(const Rect& area, int x, int y) noexcept
{
    for (std::size_t i = 0; i < engine::add_last_lengths.size(); ++i) {
        const Rect r = add_last_length_cell(area, i);
        if (x >= r.x && x < r.right() && y >= r.y && y < r.bottom()) {
            return engine::add_last_lengths[i];
        }
    }
    return std::nullopt;
}

std::string add_last_line(bool has_clip, std::uint32_t new_bars, std::size_t heard)
{
    if (!has_clip) {
        std::string s = "NEW " + std::to_string(new_bars) + (new_bars == 1 ? " BAR" : " BARS");
        if (heard > 0) {
            s += " \xc2\xb7 " + std::to_string(heard) + " HEARD";
        }
        return s;
    }
    if (heard > 0) {
        return std::to_string(heard) + (heard == 1 ? " NOTE HEARD" : " NOTES HEARD");
    }
    return "PLAY SOMETHING FIRST";
}

void ClipBarUi::label_down(std::uint8_t pitch, bool plus, double now_ms) noexcept
{
    held_.reset();
    armed_by_press_ = false;
    if (row_armed_ && (plus || *row_armed_ != pitch)) {
        row_armed_.reset(); // a press anywhere else disarms
    }
    if (!plus && !row_armed_) {
        held_ = LabelHold{pitch, now_ms};
    }
}

ClipBarUi::LabelTap ClipBarUi::label_up(bool tap) noexcept
{
    const bool armed_now = armed_by_press_;
    held_.reset();
    armed_by_press_ = false;
    if (armed_now || !tap) {
        return LabelTap::none;
    }
    if (row_armed_) {
        row_armed_.reset();
        return LabelTap::clear;
    }
    return LabelTap::touch;
}

void ClipBarUi::toggle_rec_mode() noexcept
{
    rec_mode_ = rec_mode_ == engine::RecordMode::overdub ? engine::RecordMode::replace : engine::RecordMode::overdub;
}

void ClipBarUi::pushed(engine::ClipId clip, std::string label)
{
    auto& l = labels_[clip];
    l.undo.push_back(std::move(label));
    if (l.undo.size() > clip_bar::max_undo_labels) {
        l.undo.erase(l.undo.begin());
    }
    l.redo.clear();
}

void ClipBarUi::undone(engine::ClipId clip)
{
    auto& l = labels_[clip];
    if (!l.undo.empty()) {
        l.redo.push_back(std::move(l.undo.back()));
        l.undo.pop_back();
    }
}

void ClipBarUi::redone(engine::ClipId clip)
{
    auto& l = labels_[clip];
    if (!l.redo.empty()) {
        l.undo.push_back(std::move(l.redo.back()));
        l.redo.pop_back();
    }
}

void ClipBarUi::copied(engine::ClipId copy, std::string label, std::string original, std::vector<std::string> kept_by)
{
    labels_[copy] = Labels{{std::move(label)}, {}};
    copies_[copy] = CopyInfo{std::move(original), std::move(kept_by)};
}

std::string ClipBarUi::undo_line(engine::ClipId clip, std::size_t undo_count) const
{
    if (clip == engine::no_clip || undo_count == 0) {
        return "NOTHING TO UNDO";
    }
    std::string name = "EDIT";
    if (const auto it = labels_.find(clip); it != labels_.end() && it->second.undo.size() >= undo_count &&
                                            !it->second.undo.empty()) {
        name = it->second.undo.back();
    }
    return "UNDO \xe2\x86\x92 " + name + " " + std::string(mid_dot) + " " +
           plural(static_cast<std::uint32_t>(undo_count), "STEP", "STEPS");
}

std::string ClipBarUi::copy_line(engine::ClipId clip) const
{
    const auto it = copies_.find(clip);
    if (it == copies_.end()) {
        return {};
    }
    std::string s = "COPY OF " + it->second.original;
    if (!it->second.kept_by.empty()) {
        std::string who;
        for (const auto& k : it->second.kept_by) {
            who += (who.empty() ? "" : " ") + k;
        }
        s += " " + std::string(mid_dot) + " " + who + (it->second.kept_by.size() == 1 ? " KEEPS " : " KEEP ") +
             it->second.original;
    }
    return s;
}

void ClipBarUi::forget_copy(engine::ClipId clip)
{
    copies_.erase(clip);
}

// ---------------------------------------------------------------------------
// ClipBarHeight

void ClipBarHeight::update(bool rec, std::uint64_t grid_beat, std::uint32_t beats_per_bar) noexcept
{
    if (rec) {
        grown_ = rec_grows_ && chosen_ != BottomHeight::grown;
        fold_at_.reset();
        return;
    }
    if (!grown_) {
        return;
    }
    if (!fold_at_) {
        fold_at_ = grid_beat + std::max<std::uint32_t>(1, beats_per_bar); // one bar after the pass ends
    } else if (grid_beat >= *fold_at_) {
        grown_ = false;
        fold_at_.reset();
    }
}

void ClipBarHeight::set_room(BottomHeight limit, bool rec_grows) noexcept
{
    limit_ = limit;
    rec_grows_ = rec_grows;
    if (!rec_grows_ && grown_) {
        grown_ = false;
        fold_at_.reset();
    }
}

void ClipBarHeight::next() noexcept
{
    switch (shown()) {
    case BottomHeight::folded: set(BottomHeight::normal); break;
    case BottomHeight::normal: set(limit_ == BottomHeight::grown ? BottomHeight::grown : BottomHeight::folded); break;
    case BottomHeight::grown: set(BottomHeight::folded); break;
    }
}

// ---------------------------------------------------------------------------
// MIDI learn

namespace {
constexpr std::array<std::string_view, clip_bar_action_count> action_names{
    "clip_rec",        "clip_add_last",   "clip_undo",       "clip_redo",        "clip_launch",
    "clip_new",        "clip_keep",       "clip_recent",     "clip_share",       "clip_launch_q",
    "clip_rows",       "clip_rows_up",    "clip_rows_down",  "clip_page_prev",   "clip_page_next",
    "clip_follow",     "clip_step",       "clip_length",     "clip_double",      "clip_shift_left",
    "clip_shift_right", "clip_trans_down", "clip_trans_up",  "clip_clear_all",   "clip_mode",
    "clip_input_q",    "clip_height",     "clip_lane",       "clip_recent_prev", "clip_recent_next",
    "clip_recent_load", "clip_hum",        "clip_text"};
} // namespace

std::string_view clip_bar_action_name(ClipBarAction action) noexcept
{
    const auto i = static_cast<std::size_t>(action);
    return i < action_names.size() ? action_names[i] : std::string_view{};
}

std::optional<ClipBarAction> parse_clip_bar_action(std::string_view name) noexcept
{
    for (std::size_t i = 0; i < action_names.size(); ++i) {
        if (action_names[i] == name) {
            return static_cast<ClipBarAction>(i);
        }
    }
    return std::nullopt;
}

ClipBarAction header_action(ClipHeaderTile tile) noexcept
{
    switch (tile) {
    case ClipHeaderTile::rows: return ClipBarAction::rows;
    case ClipHeaderTile::rows_up: return ClipBarAction::rows_up;
    case ClipHeaderTile::rows_down: return ClipBarAction::rows_down;
    case ClipHeaderTile::page_prev: return ClipBarAction::page_prev;
    case ClipHeaderTile::page: return ClipBarAction::follow;
    case ClipHeaderTile::page_next: return ClipBarAction::page_next;
    case ClipHeaderTile::step: return ClipBarAction::step;
    case ClipHeaderTile::length: return ClipBarAction::length;
    case ClipHeaderTile::double_len: return ClipBarAction::double_len;
    case ClipHeaderTile::shift_left: return ClipBarAction::shift_left;
    case ClipHeaderTile::shift_right: return ClipBarAction::shift_right;
    case ClipHeaderTile::trans_down: return ClipBarAction::trans_down;
    case ClipHeaderTile::trans_up: return ClipBarAction::trans_up;
    case ClipHeaderTile::clear_all: return ClipBarAction::clear_all;
    case ClipHeaderTile::height: return ClipBarAction::height;
    }
    return ClipBarAction::rows;
}

// ---------------------------------------------------------------------------
// RECENT CLIPS

RecentClipsLayout layout_recent_clips(Rect area, std::size_t entries, std::size_t highlight)
{
    RecentClipsLayout l;
    const int h = recent_clip_row_height;
    l.close = {area.right() - 8 - 110, area.y + 6, 110, min_target_px};
    l.title = {area.x + 8, area.y, std::max(0, l.close.x - 8 - (area.x + 8)), h};
    const int fits = std::max(0, (area.h - h) / h);
    const auto f = static_cast<std::size_t>(fits);
    if (f > 0 && highlight >= f) {
        l.first = highlight - f + 1;
    }
    for (std::size_t i = l.first; i < entries && i - l.first < f; ++i) {
        l.rows.push_back({area.x, area.y + h + static_cast<int>(i - l.first) * h, area.w, h});
    }
    return l;
}

std::string kept_when(std::int64_t kept, std::int64_t now)
{
    const std::int64_t s = std::max<std::int64_t>(0, (now - kept) / 1000);
    if (s < 60) {
        return "JUST NOW";
    }
    if (s < 3600) {
        return std::to_string(s / 60) + " MIN AGO";
    }
    if (s < 86400) {
        return std::to_string(s / 3600) + " H AGO";
    }
    const std::int64_t days = s / 86400;
    return days == 1 ? "YESTERDAY" : std::to_string(days) + " DAYS AGO";
}

// ---------------------------------------------------------------------------
// Demo

std::optional<ClipBarDemo> parse_clip_bar_demo(std::string_view name)
{
    ClipBarDemo d;
    d.name = std::string(name);
    if (name == "steps") {
    } else if (name == "quarter") {
        d.step = StepLength::quarter;
    } else if (name == "half") {
        d.step = StepLength::half;
    } else if (name == "bar") {
        d.step = StepLength::bar;
    } else if (name == "empty") {
        d.empty = true;
    } else if (name == "playing") {
        d.playing = true;
    } else if (name == "armed") {
        d.playing = true;
        d.armed = true;
    } else if (name == "rec") {
        d.playing = true;
        d.recording = true;
        d.heard = true;
    } else if (name == "linked") {
        d.linked = true;
    } else if (name == "copy") {
        d.copy = true;
    } else if (name == "recent") {
        d.recent = true;
    } else if (name == "undo") {
        d.undo = true;
    } else if (name == "heard") {
        d.heard = true;
    } else if (name == "veldrag") {
        d.vel_drag = true;
    } else if (name == "veldrag-lane") {
        d.vel_drag = true;
        d.vel_drag_lane = true;
    } else if (name == "addlastlen") { // issue #372
        d.add_last_len = true;
    } else if (name == "clearrow") { // issue #370
        d.clear_row = true;
    } else if (name.starts_with("text")) { // issue #354
        const auto what = name.substr(4);
        d.speech = true;
        d.playing = what.empty() || what == "ja" || what == "phrase";
        d.typing = what == "edit" || what == "jaedit";
        d.japanese = what == "ja" || what == "jaedit";
        d.phrase = what == "phrase";
        // The demo clip's 24 notes: 24 syllables, 28 and 9.
        const std::string even = "Silver rain, quiet water, carry me over the river tonight, over the silent, sleeping hill";
        d.sound_text = "Hello world, this is the machine singing tonight";
        if (what.empty() || d.phrase || what == "edit") {
            d.text = even;
        } else if (what == "many") {
            d.text = even + ", and then we go";
        } else if (what == "few") {
            d.text = "Over the river, we go home";
        } else if (d.japanese) { // kyou no yoru wa / kirei na hoshi ga / zutto hikaru yo / konnichiwa
            d.sound_text = "\xe3\x81\x93\xe3\x82\x93\xe3\x81\xab\xe3\x81\xa1\xe3\x82\x8f";
            d.text = "\xe3\x81\x8d\xe3\x82\x87\xe3\x81\x86\xe3\x81\xae \xe3\x82\x88\xe3\x82\x8b\xe3\x82\x8f "
                     "\xe3\x81\x8d\xe3\x82\x8c\xe3\x81\x84\xe3\x81\xaa \xe3\x81\xbb\xe3\x81\x97\xe3\x81\x8c "
                     "\xe3\x81\x9a\xe3\x81\xa3\xe3\x81\xa8 \xe3\x81\xb2\xe3\x81\x8b\xe3\x82\x8b\xe3\x82\x88 "
                     "\xe3\x82\xb3\xe3\x83\xbc\xe3\x83\x92\xe3\x83\xbc";
        } else if (what != "default") {
            return std::nullopt;
        }
    } else {
        return std::nullopt;
    }
    return d;
}

namespace {
struct DemoNote {
    std::uint8_t pitch;
    std::uint32_t step;
    std::uint32_t steps;
    std::uint8_t velocity;
};
// The 0056 canvas's clip: C3 D#3 G3 A#3 over 4 bars of 1/16.
constexpr std::array<DemoNote, 24> demo_notes{{
    {60, 0, 1, 120}, {60, 6, 2, 92},  {60, 10, 1, 70},  {63, 4, 1, 100}, {63, 12, 1, 84},  {67, 2, 1, 60},
    {67, 8, 4, 127}, {67, 14, 1, 52}, {60, 16, 1, 120}, {60, 22, 1, 88}, {63, 20, 2, 100}, {67, 24, 4, 110},
    {67, 30, 1, 64}, {60, 32, 1, 120}, {60, 38, 2, 92}, {63, 36, 1, 100}, {67, 40, 4, 127}, {70, 46, 1, 96},
    {60, 48, 1, 124}, {60, 52, 1, 80}, {63, 54, 1, 96}, {67, 56, 2, 112}, {70, 60, 1, 72}, {70, 62, 1, 100},
}};
constexpr std::array<DemoNote, 5> demo_ghosts{{
    {63, 2, 1, 90}, {60, 14, 1, 104}, {70, 9, 1, 80}, {67, 18, 1, 96}, {63, 27, 1, 88},
}};
ClipNote to_note(const DemoNote& d)
{
    ClipNote n;
    n.pitch = d.pitch;
    n.start = d.step * 240;
    n.length = d.steps * 240;
    n.velocity = d.velocity;
    n.accent = d.velocity >= 127;
    return n;
}
} // namespace

ClipContents demo_clip_contents()
{
    ClipContents c;
    c.beats = 4 * engine::clip_beats_per_bar;
    for (const DemoNote& d : demo_notes) {
        c.notes.push_back(to_note(d));
    }
    return engine::normalize(std::move(c));
}

std::vector<ClipNote> demo_heard_notes()
{
    std::vector<ClipNote> out;
    for (const DemoNote& d : demo_ghosts) {
        out.push_back(to_note(d));
    }
    return out;
}

std::vector<RecentClipRow> demo_recent_clip_rows(std::int64_t now)
{
    constexpr std::int64_t min = 60 * 1000;
    return {
        {"CLIP_012", 4, 24, now - 2 * min},      {"CLIP_011", 2, 9, now - 12 * min},
        {"CLIP_010", 1, 4, now - 40 * min},      {"HATS_16", 1, 16, now - 5 * 60 * min},
        {"BASSLINE_A", 8, 31, now - 26 * 60 * min}, {"CLIP_007", 2, 12, now - 3 * 24 * 60 * min},
        {"STABS", 2, 8, now - 4 * 24 * 60 * min}, {"CLIP_003", 1, 6, now - 6 * 24 * 60 * min},
    };
}

void demo_clip_bar_state(ViewState& state, const ClipBarDemo& demo, const ClipContents& contents, engine::ClipId clip,
                         std::size_t track, double now_ms)
{
    if (track >= max_tracks || !demo.playing) {
        return;
    }
    // 120 BPM, 1/16: a step every 125 ms.
    const std::uint32_t steps = engine::step_count(contents);
    const auto step = static_cast<std::uint32_t>(now_ms / 125.0) % std::max<std::uint32_t>(1, steps);
    auto& t = state.tracks[track];
    t.clip = clip;
    t.clip_playing = true;
    t.step = static_cast<std::uint16_t>(step);
    t.steps = static_cast<std::uint16_t>(steps);
    t.clip_pitches = {};
    const engine::ClipTick tick = step * engine::ticks_per_step(contents.step);
    std::uint8_t sounding = 0;
    for (const ClipNote& n : contents.notes) {
        if (n.start <= tick && tick < n.end()) {
            t.clip_pitches[n.pitch / 64] |= std::uint64_t{1} << (n.pitch % 64);
            ++sounding;
        }
    }
    t.sounding = sounding;
    state.transport.playing = true;
    state.transport.bar = step / 16;
    state.transport.beat = (step % 16) / 4;
    t.rec_armed = demo.armed;
    t.rec_beats_left = demo.armed ? 4 - (step % 16) / 4 : 0;
    t.recording = demo.recording;
}

} // namespace pun::ui
