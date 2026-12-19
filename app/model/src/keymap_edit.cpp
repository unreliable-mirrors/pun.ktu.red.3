// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/keymap_edit.hpp>

#include <pun/ui/note_name.hpp>
#include <pun/ui/shape.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <set>

namespace pun::ui {

namespace {

using engine::KeymapZone;
namespace k = keymap_edit;

constexpr std::string_view dot = " \xc2\xb7 "; // " · "

constexpr std::array<KeymapCtlSpec, keymap_ctl_count> specs{{
    {KeymapCtl::key_lo, CtlKind::tile, "Key Lo", "key_lo"},
    {KeymapCtl::key_hi, CtlKind::tile, "Key Hi", "key_hi"},
    {KeymapCtl::root, CtlKind::tile, "Root", "root"},
    {KeymapCtl::fine, CtlKind::tile, "Fine", "fine"},
    {KeymapCtl::set_root, CtlKind::tap, "Set Root", "set_root"},
    {KeymapCtl::vel_lo, CtlKind::tile, "Vel Lo", "vel_lo"},
    {KeymapCtl::vel_hi, CtlKind::tile, "Vel Hi", "vel_hi"},
    {KeymapCtl::gain, CtlKind::tile, "Gain", "gain"},
    {KeymapCtl::pan, CtlKind::tile, "Pan", "pan"},
    {KeymapCtl::play_range, CtlKind::tap, "Play Range", "play_range"},
    {KeymapCtl::round_robin, CtlKind::tap, "Round Robin", "rr_next"},
    {KeymapCtl::loop, CtlKind::on, "Loop", "loop"},
    {KeymapCtl::xfade, CtlKind::tile, "X-Fade", "xfade"},
    {KeymapCtl::sample, CtlKind::tap, "Sample \xc2\xb7 Tap: Replace", "replace"},
    {KeymapCtl::varispeed, CtlKind::on, "Varispeed", "varispeed"},
    {KeymapCtl::prev, CtlKind::tap, "Zone", "zone_prev"},
    {KeymapCtl::next, CtlKind::tap, "Zone", "zone_next"},
    {KeymapCtl::follow, CtlKind::on, "Follow Play", "follow"},
    {KeymapCtl::audition, CtlKind::tap, "Audition", "audition"},
    {KeymapCtl::aud_vel, CtlKind::tap, "Aud Vel", "audition_vel"},
    {KeymapCtl::vel_axis, CtlKind::choice, "Vel Axis", "vel_axis"},
    {KeymapCtl::sound, CtlKind::choice, "Edit", "sound"},
    {KeymapCtl::view_down, CtlKind::tap, "Keys", "view_down"},
    {KeymapCtl::view_up, CtlKind::tap, "", "view_up"},
    {KeymapCtl::done, CtlKind::tap, "", "done"},
    {KeymapCtl::page, CtlKind::tap, "", "page"},
    {KeymapCtl::pick, CtlKind::choice, "Pick", "pick"},
    {KeymapCtl::add, CtlKind::tap, "Add", "add"},
    {KeymapCtl::split_key, CtlKind::tap, "Split", "split_key"},
    {KeymapCtl::split_vel, CtlKind::tap, "Split", "split_vel"},
    {KeymapCtl::merge, CtlKind::tap, "Merge", "merge"},
    {KeymapCtl::del, CtlKind::tap, "Delete", "delete"},
}};

std::size_t idx(KeymapCtl c) noexcept
{
    return static_cast<std::size_t>(c);
}

std::string pad_number(int v, int digits)
{
    char buf[16];
    std::snprintf(buf, sizeof buf, "%0*d", digits, v);
    return buf;
}

std::string key_range_text(int lo, int hi)
{
    return lo == hi ? note_name(lo) : note_name(lo) + "-" + note_name(hi);
}

std::string fine_text(double cents)
{
    const int c = static_cast<int>(std::lround(cents));
    return std::string(c < 0 ? "-" : "+") + pad_number(std::abs(c), 2) + " CT";
}

bool same_ranges(const KeymapZone& a, const KeymapZone& b) noexcept
{
    return a.key_lo == b.key_lo && a.key_hi == b.key_hi && a.vel_lo == b.vel_lo && a.vel_hi == b.vel_hi;
}

std::vector<KeymapZone> copy_of(std::span<const KeymapZone> zones)
{
    return {zones.begin(), zones.end()};
}

} // namespace

const KeymapCtlSpec& keymap_ctl_spec(KeymapCtl ctl) noexcept
{
    return specs[std::min(idx(ctl), keymap_ctl_count - 1)];
}

std::vector<std::string> keymap_ctl_choices(KeymapCtl ctl, bool compact)
{
    switch (ctl) {
    case KeymapCtl::vel_axis: return {compact ? "LIN" : "LINEAR", "BANDS"};
    case KeymapCtl::sound: return {"A", "B"};
    case KeymapCtl::pick:
        if (compact) {
            return {"ZONE", "LAYR", "STCK"};
        }
        return {"ZONE", "LAYER", "STACK"};
    default: return {};
    }
}

// ---------------------------------------------------------------------------
// Layout

std::string_view keymap_page_name(KeymapPage page) noexcept
{
    return page == KeymapPage::shared ? "SHARED" : page == KeymapPage::edit ? "EDIT" : "ZONE";
}

bool keymap_compact(int width) noexcept
{
    return width < k::compact_below;
}

KeymapEditLayout layout_keymap_edit(int w, int h, int page)
{
    KeymapEditLayout l;
    l.compact = keymap_compact(w);
    const int x0 = k::pad;
    const int cw = std::max(0, w - 2 * k::pad);
    const int right = x0 + cw;
    const auto set = [&](KeymapCtl c, Rect r) { l.rects[idx(c)] = r; };

    // The header: the controls from the right, the title in what is left.
    l.header = Rect{0, 0, w, k::header_h};
    {
        int x = right;
        const auto take = [&](KeymapCtl c, int width) {
            x -= width;
            set(c, Rect{x, 0, width, k::row_h});
            x -= 8;
        };
        if (l.compact) {
            take(KeymapCtl::done, 80);
            take(KeymapCtl::sound, 56);
            take(KeymapCtl::vel_axis, 96);
            take(KeymapCtl::view_up, 44);
            x += 8 - 108; // the keys in view, printed between ◀ and ▶
            take(KeymapCtl::view_down, 44);
        } else {
            take(KeymapCtl::done, 96);
            take(KeymapCtl::sound, 64);
            take(KeymapCtl::vel_axis, 120);
        }
        const int tw = std::max(0, x - x0);
        l.title = Rect{x0, l.compact ? 14 : 10, tw, l.compact ? 20 : 24};
        l.info = Rect{x0, l.title.bottom() + 2, tw, 16};
    }

    const int gutter = l.compact ? k::gutter_compact : k::gutter_wide;
    int y = k::header_h + 4;
    if (l.compact) {
        l.overview = Rect{x0 + gutter, y, cw - gutter, k::overview_h};
        y += k::overview_h + 2;
    }
    // Under the map, from the bottom up: what the rest needs.
    const int wave_box = (l.compact ? k::compact_wave_h : k::wide_wave_h) + k::tabs_h + k::readout_h;
    const int fields_h = 3 * k::row_h + 2 * k::gap;
    const int lower = l.compact ? wave_box + k::gap + k::row_h + k::gap + k::shared_h
                                : std::max(wave_box, fields_h) + k::gap + k::row_h + k::gap + k::shared_h;
    const int after_strip = l.compact ? 6 : 8;
    const int map_h = std::clamp(h - y - k::strip_h - after_strip - lower, k::min_map_h, k::max_map_h);
    l.gutter = Rect{x0, y, gutter - 8, map_h};
    l.map = Rect{x0 + gutter, y, cw - gutter, map_h};
    y += map_h;
    l.strip_gutter = Rect{x0, y, gutter - 8, k::strip_h};
    l.strip = Rect{x0 + gutter, y, cw - gutter, k::strip_h};
    y += k::strip_h + after_strip;

    if (l.compact) {
        l.wave = Rect{x0, y, cw, k::compact_wave_h};
        l.tabs = Rect{x0, l.wave.bottom(), cw, k::tabs_h};
        l.readout = Rect{x0, l.tabs.bottom(), cw, k::readout_h};
        y = l.readout.bottom() + k::gap;
        int x = x0;
        // Issue #457: PICK takes UNDO's room (UNDO is the set's, Ctrl+Z; ADR 0481).
        for (const auto& [c, width] : std::initializer_list<std::pair<KeymapCtl, int>>{
                 {KeymapCtl::prev, 88}, {KeymapCtl::next, 88}, {KeymapCtl::follow, 104},
                 {KeymapCtl::audition, 112}, {KeymapCtl::aud_vel, 96}, {KeymapCtl::pick, 264}}) {
            set(c, Rect{x, y, width, k::row_h});
            x += width + 8;
        }
        y += k::row_h + k::gap;
        // The paged row: ZONE (the knobs), ZONE (the rest), SHARED (SHAPE's).
        l.pages = keymap_page_count;
        l.page = std::clamp(page, 0, l.pages - 1);
        const int page_w = 80;
        set(KeymapCtl::page, Rect{right - page_w, y + 4, page_w, k::row_h});
        const int row_w = cw - page_w - 8;
        const auto page_of = static_cast<KeymapPage>(l.page);
        if (page_of == KeymapPage::shared) {
            l.shared = Rect{x0, y, row_w, k::shared_h};
        } else {
            constexpr int units = 8;
            const int unit = (row_w - (units - 1) * 8) / units;
            int u = 0;
            const auto put = [&](KeymapCtl c, int n) {
                set(c, Rect{x0 + u * (unit + 8), y + 4, n * unit + (n - 1) * 8, k::row_h});
                u += n;
            };
            if (page_of == KeymapPage::zone) {
                for (const auto c : {KeymapCtl::key_lo, KeymapCtl::key_hi, KeymapCtl::root, KeymapCtl::fine,
                                     KeymapCtl::vel_lo, KeymapCtl::vel_hi, KeymapCtl::gain, KeymapCtl::pan}) {
                    put(c, 1);
                }
            } else if (page_of == KeymapPage::edit) {
                put(KeymapCtl::add, 2);
                put(KeymapCtl::split_key, 1);
                put(KeymapCtl::split_vel, 1);
                put(KeymapCtl::merge, 1);
                put(KeymapCtl::del, 2);
            } else {
                for (const auto c : {KeymapCtl::set_root, KeymapCtl::varispeed, KeymapCtl::play_range,
                                     KeymapCtl::round_robin, KeymapCtl::loop, KeymapCtl::xfade}) {
                    put(c, 1);
                }
                put(KeymapCtl::sample, 2);
            }
        }
        return l;
    }

    // Wide: the wave beside the fields' grid, the actions, the shared row.
    // The fields keep at least min_field_w a column.
    const int wave_w = std::clamp(cw - k::column_gap - k::field_columns * k::min_field_w, 0, k::wave_w_wide);
    const int box_h = std::max(wave_box, fields_h);
    l.wave = Rect{x0, y, wave_w, box_h - k::tabs_h - k::readout_h};
    l.tabs = Rect{x0, l.wave.bottom(), wave_w, k::tabs_h};
    l.readout = Rect{x0, l.tabs.bottom(), wave_w, k::readout_h};
    {
        const int gx = x0 + wave_w + k::column_gap;
        const int gw = std::max(0, right - gx);
        const int col = (gw - (k::field_columns - 1) * k::gap) / k::field_columns;
        // Each row's controls and the columns they span (6 a row). VARISPEED
        // (issue #262) sits with the pitch fields, Root and Fine.
        struct Cell {
            KeymapCtl ctl;
            int span;
        };
        const std::array<std::vector<Cell>, 3> grid{{
            {{KeymapCtl::key_lo, 1}, {KeymapCtl::key_hi, 1}, {KeymapCtl::root, 1}, {KeymapCtl::fine, 1},
             {KeymapCtl::set_root, 1}, {KeymapCtl::varispeed, 1}},
            {{KeymapCtl::vel_lo, 1}, {KeymapCtl::vel_hi, 1}, {KeymapCtl::gain, 1}, {KeymapCtl::pan, 1},
             {KeymapCtl::play_range, 2}},
            {{KeymapCtl::round_robin, 1}, {KeymapCtl::loop, 1}, {KeymapCtl::xfade, 1}, {KeymapCtl::sample, 3}},
        }};
        for (std::size_t r = 0; r < grid.size(); ++r) {
            int c = 0;
            for (const auto& cell : grid[r]) {
                set(cell.ctl, Rect{gx + c * (col + k::gap), y + static_cast<int>(r) * (k::row_h + k::gap),
                                   cell.span * col + (cell.span - 1) * k::gap, k::row_h});
                c += cell.span;
            }
        }
    }
    y += box_h + k::gap;
    int x = x0;
    for (const auto& [c, width] : std::initializer_list<std::pair<KeymapCtl, int>>{
             {KeymapCtl::prev, 88}, {KeymapCtl::next, 88}, {KeymapCtl::follow, 104},
             {KeymapCtl::audition, 104}, {KeymapCtl::aud_vel, 96}}) {
        set(c, Rect{x, y, width, k::row_h});
        x += width + 8;
    }
    // Issue #202: the editing actions after a gap. Issue #457: UNDO's room
    // (92 px) went to ADD ZONE..., SPLIT KEY / VEL and MERGE (ADR 0481).
    x += 8;
    for (const auto& [c, width] : std::initializer_list<std::pair<KeymapCtl, int>>{
             {KeymapCtl::pick, 192}, {KeymapCtl::add, 144}, {KeymapCtl::split_key, 120}, {KeymapCtl::split_vel, 120},
             {KeymapCtl::merge, 112}, {KeymapCtl::del, 104}}) {
        if (x + width > right) {
            break; // never past the block (they all fit from 1400 px)
        }
        set(c, Rect{x, y, width, k::row_h});
        x += width + 8;
    }
    y += k::row_h + k::gap;
    l.shared_label = Rect{x0, y + 4, k::shared_label_w, k::row_h};
    l.shared = Rect{x0 + k::shared_label_w + 8, y, std::max(0, cw - k::shared_label_w - 8), k::shared_h};
    return l;
}

// ---------------------------------------------------------------------------
// The map

KeyView wide_key_view(std::span<const KeymapZone> zones) noexcept
{
    int lo = k::wide_first_key;
    int hi = k::wide_last_key;
    for (const auto& z : zones) {
        lo = std::min<int>(lo, z.key_lo);
        hi = std::max<int>(hi, z.key_hi);
    }
    return KeyView{lo, hi - lo + 1};
}

KeyView compact_key_view(int first) noexcept
{
    return KeyView{std::clamp(first, 0, 128 - k::compact_keys), k::compact_keys};
}

KeyView key_view_showing(const KeyView& view, int lo, int hi) noexcept
{
    if (view.holds(lo) && view.holds(std::min(hi, lo + view.count - 1))) {
        return view;
    }
    if (lo < view.first || hi - lo + 1 >= view.count) {
        return compact_key_view(lo - (hi - lo + 1 >= view.count ? 0 : 2));
    }
    return compact_key_view(hi - view.count + 3);
}

KeyView initial_key_view(std::span<const KeymapZone> zones, bool compact, std::size_t selected) noexcept
{
    if (!compact) {
        return wide_key_view(zones);
    }
    if (selected < zones.size()) {
        return key_view_showing(compact_key_view(48), zones[selected].key_lo, zones[selected].key_hi);
    }
    return compact_key_view(48);
}

int key_x(const Rect& area, const KeyView& view, int key) noexcept
{
    if (view.count <= 0) {
        return area.x;
    }
    return area.x + static_cast<int>(std::lround(static_cast<double>(key - view.first) * area.w / view.count));
}

std::optional<int> key_at(const Rect& area, const KeyView& view, int x) noexcept
{
    if (x < area.x || x >= area.right() || area.w <= 0) {
        return std::nullopt;
    }
    const int key = view.first + static_cast<int>(static_cast<double>(x - area.x) * view.count / area.w);
    return std::clamp(key, view.first, view.last());
}

VelScale vel_scale(std::span<const KeymapZone> zones, VelAxis axis)
{
    std::set<int> edges{0, 127};
    for (const auto& z : zones) {
        edges.insert(std::clamp<int>(z.vel_lo, 1, 127) - 1);
        edges.insert(std::clamp<int>(z.vel_hi, 1, 127));
    }
    VelScale s;
    s.axis = axis;
    s.edges.assign(edges.begin(), edges.end());
    return s;
}

double vel_y(const Rect& map, const VelScale& scale, int v) noexcept
{
    const double bottom = map.bottom();
    const double h = map.h;
    v = std::clamp(v, 0, 127);
    if (scale.axis == VelAxis::linear || scale.edges.size() < 2) {
        return bottom - static_cast<double>(v) / 127.0 * h;
    }
    const auto& e = scale.edges;
    const std::size_t bands = e.size() - 1;
    std::size_t j = 0;
    while (j + 1 < bands && v > e[j + 1]) {
        ++j;
    }
    const double span = std::max(1, e[j + 1] - e[j]);
    const double f = std::clamp(static_cast<double>(v - e[j]) / span, 0.0, 1.0);
    return bottom - (static_cast<double>(j) + f) * h / static_cast<double>(bands);
}

std::vector<VelBand> vel_bands(const VelScale& scale)
{
    std::vector<VelBand> out;
    for (std::size_t j = 0; j + 1 < scale.edges.size(); ++j) {
        out.push_back(VelBand{scale.edges[j] + 1, scale.edges[j + 1]});
    }
    return out;
}

std::string vel_band_text(const VelBand& band)
{
    return pad_number(band.lo, 3) + "-" + pad_number(band.hi, 3);
}

bool zone_missing(const KeymapZone& zone) noexcept
{
    return zone.sample == nullptr || zone.sample->frames() <= 0;
}

bool MapTile::holds(std::size_t zone) const noexcept
{
    return std::find(zones.begin(), zones.end(), static_cast<std::uint16_t>(zone)) != zones.end();
}

std::vector<MapTile> map_tiles(std::span<const KeymapZone> zones)
{
    std::vector<MapTile> tiles;
    std::vector<int> tile_of(zones.size(), -1);
    for (std::size_t i = 0; i < zones.size(); ++i) {
        const auto& z = zones[i];
        if (z.group != 0) {
            // A stack: an earlier zone of the group with the same ranges.
            for (std::size_t j = 0; j < i; ++j) {
                if (zones[j].group == z.group && same_ranges(zones[j], z)) {
                    auto& t = tiles[static_cast<std::size_t>(tile_of[j])];
                    t.zones.push_back(static_cast<std::uint16_t>(i));
                    t.missing = t.missing || zone_missing(z);
                    t.varispeed = t.varispeed || z.varispeed;
                    tile_of[i] = tile_of[j];
                    break;
                }
            }
            if (tile_of[i] >= 0) {
                continue;
            }
        }
        MapTile t;
        t.zones.push_back(static_cast<std::uint16_t>(i));
        t.key_lo = z.key_lo;
        t.key_hi = z.key_hi;
        t.vel_lo = z.vel_lo;
        t.vel_hi = z.vel_hi;
        t.root = z.root_key;
        t.missing = zone_missing(z);
        t.varispeed = z.varispeed;
        tile_of[i] = static_cast<int>(tiles.size());
        tiles.push_back(std::move(t));
    }
    return tiles;
}

std::optional<std::size_t> tile_of_zone(std::span<const MapTile> tiles, std::size_t zone) noexcept
{
    for (std::size_t t = 0; t < tiles.size(); ++t) {
        if (tiles[t].holds(zone)) {
            return t;
        }
    }
    return std::nullopt;
}

std::optional<Rect> range_rect(const Rect& map, const KeyView& view, const VelScale& scale, int key_lo, int key_hi,
                               int vel_lo, int vel_hi) noexcept
{
    const int lo = std::max(key_lo, view.first);
    const int hi = std::min(key_hi, view.last());
    if (lo > hi) {
        return std::nullopt;
    }
    const int x0 = key_x(map, view, lo);
    const int x1 = key_x(map, view, hi + 1);
    const int y0 = static_cast<int>(std::lround(vel_y(map, scale, vel_hi)));
    const int y1 = static_cast<int>(std::lround(vel_y(map, scale, vel_lo - 1)));
    return Rect{x0, y0, std::max(1, x1 - x0), std::max(1, y1 - y0)};
}

std::optional<Rect> tile_rect(const Rect& map, const KeyView& view, const VelScale& scale, const MapTile& tile) noexcept
{
    return range_rect(map, view, scale, tile.key_lo, tile.key_hi, tile.vel_lo, tile.vel_hi);
}

std::vector<Overlap> map_overlaps(std::span<const MapTile> tiles)
{
    std::vector<Overlap> out;
    for (std::size_t a = 0; a < tiles.size(); ++a) {
        for (std::size_t b = a + 1; b < tiles.size(); ++b) {
            const auto& x = tiles[a];
            const auto& y = tiles[b];
            const int klo = std::max(x.key_lo, y.key_lo);
            const int khi = std::min(x.key_hi, y.key_hi);
            const int vlo = std::max(x.vel_lo, y.vel_lo);
            const int vhi = std::min(x.vel_hi, y.vel_hi);
            if (klo <= khi && vlo <= vhi) {
                out.push_back(Overlap{a, b, klo, khi, vlo, vhi});
            }
        }
    }
    return out;
}

std::size_t missing_count(std::span<const KeymapZone> zones) noexcept
{
    return static_cast<std::size_t>(std::count_if(zones.begin(), zones.end(), [](const KeymapZone& z) {
        return zone_missing(z);
    }));
}

std::optional<std::size_t> hit_tile(const Rect& map, const KeyView& view, const VelScale& scale,
                                    std::span<const MapTile> tiles, int x, int y, std::optional<std::size_t> on_top)
{
    const auto inside = [&](std::size_t t) {
        const auto r = tile_rect(map, view, scale, tiles[t]);
        return r && x >= r->x && x < r->right() && y >= r->y && y < r->bottom();
    };
    if (on_top && *on_top < tiles.size() && inside(*on_top)) {
        return on_top;
    }
    for (std::size_t t = tiles.size(); t-- > 0;) {
        if (inside(t)) {
            return t;
        }
    }
    return std::nullopt;
}

std::uint16_t tap_tile(const MapTile& tile, std::optional<std::size_t> selected) noexcept
{
    if (tile.zones.empty()) {
        return 0;
    }
    if (selected && tile.stack()) {
        for (std::size_t i = 0; i < tile.zones.size(); ++i) {
            if (tile.zones[i] == *selected) {
                return tile.zones[(i + 1) % tile.zones.size()];
            }
        }
    }
    return tile.zones.front();
}

std::string stack_marks(const MapTile& tile, std::optional<std::size_t> shown)
{
    if (!tile.stack()) {
        return {};
    }
    std::string out;
    for (const auto z : tile.zones) {
        out += shown && z == *shown ? "\xe2\x96\xa0" : "\xe2\x96\xa1"; // ■ □
    }
    return out;
}

// ---------------------------------------------------------------------------
// The selection

std::vector<std::uint16_t> zone_order(std::span<const KeymapZone> zones)
{
    std::vector<std::uint16_t> order(zones.size());
    std::iota(order.begin(), order.end(), std::uint16_t{0});
    std::stable_sort(order.begin(), order.end(), [&](std::uint16_t a, std::uint16_t b) {
        const auto& x = zones[a];
        const auto& y = zones[b];
        if (x.vel_lo != y.vel_lo) {
            return x.vel_lo < y.vel_lo;
        }
        return x.key_lo < y.key_lo;
    });
    return order;
}

std::size_t step_zone(std::span<const KeymapZone> zones, std::size_t selected, int delta)
{
    if (zones.empty()) {
        return 0;
    }
    const auto order = zone_order(zones);
    const auto it = std::find(order.begin(), order.end(), static_cast<std::uint16_t>(selected));
    const auto n = static_cast<long>(order.size());
    const long at = it == order.end() ? 0 : static_cast<long>(it - order.begin());
    const long to = ((at + delta) % n + n) % n;
    return order[static_cast<std::size_t>(to)];
}

std::size_t zone_position(std::span<const KeymapZone> zones, std::size_t selected)
{
    const auto order = zone_order(zones);
    const auto it = std::find(order.begin(), order.end(), static_cast<std::uint16_t>(selected));
    return it == order.end() ? 0 : static_cast<std::size_t>(it - order.begin()) + 1;
}

std::vector<std::uint16_t> zones_at(std::span<const KeymapZone> zones, int key, int vel)
{
    std::vector<std::uint16_t> out;
    for (std::size_t i = 0; i < zones.size(); ++i) {
        const auto& z = zones[i];
        if (key >= z.key_lo && key <= z.key_hi && vel >= z.vel_lo && vel <= z.vel_hi) {
            out.push_back(static_cast<std::uint16_t>(i));
        }
    }
    return out;
}

std::optional<std::uint16_t> follow_zone(std::span<const KeymapZone> zones, int key, int vel,
                                         const std::vector<bool>& sounding)
{
    const auto at = zones_at(zones, key, vel);
    if (at.empty()) {
        return std::nullopt;
    }
    for (const auto z : at) {
        if (z < sounding.size() && sounding[z]) {
            return z;
        }
    }
    return at.front();
}

std::vector<bool> sounding_zones(const PlayheadsView& heads, std::size_t track, engine::SoundSlot slot,
                                 std::size_t zone_count)
{
    std::vector<bool> out(zone_count, false);
    const bool b = slot == engine::SoundSlot::b;
    for (std::size_t i = 0; i < heads.count && i < heads.shown.size(); ++i) {
        const auto& h = heads.shown[i];
        if (h.track == track && h.b == b && h.keymap_zone >= 0 && static_cast<std::size_t>(h.keymap_zone) < zone_count) {
            out[static_cast<std::size_t>(h.keymap_zone)] = true;
        }
    }
    return out;
}

std::vector<int> sounding_keys(const PlayheadsView& heads, std::size_t track)
{
    std::vector<int> out;
    for (std::size_t i = 0; i < heads.count && i < heads.shown.size(); ++i) {
        const auto& h = heads.shown[i];
        if (h.track == track && std::find(out.begin(), out.end(), h.note) == out.end()) {
            out.push_back(h.note);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

int next_aud_vel(int vel) noexcept
{
    for (std::size_t i = 0; i < aud_vels.size(); ++i) {
        if (vel < aud_vels[i] + 1) {
            return vel == aud_vels[i] ? aud_vels[(i + 1) % aud_vels.size()] : aud_vels[i];
        }
    }
    return aud_vels.front();
}

std::string aud_vel_text(int vel)
{
    const char* name = vel < 64 ? "PP" : vel < 100 ? "MF" : "FF";
    return std::string(name) + " " + pad_number(std::clamp(vel, 1, 127), 3);
}

// ---------------------------------------------------------------------------
// The fields

ValueSpec keymap_value_spec(KeymapCtl ctl)
{
    switch (ctl) {
    case KeymapCtl::key_lo: return ValueSpec{0.0f, 127.0f, 0.0f, 0};
    case KeymapCtl::key_hi: return ValueSpec{0.0f, 127.0f, 127.0f, 0};
    case KeymapCtl::root: return ValueSpec{0.0f, 127.0f, 60.0f, 0};
    case KeymapCtl::fine: return ValueSpec{-100.0f, 100.0f, 0.0f, 0, Curve::linear, "CT", true};
    case KeymapCtl::vel_lo: return ValueSpec{1.0f, 127.0f, 1.0f, 0};
    case KeymapCtl::vel_hi: return ValueSpec{1.0f, 127.0f, 127.0f, 0};
    case KeymapCtl::gain:
        return ValueSpec{static_cast<float>(KeymapZone::min_gain_db), static_cast<float>(KeymapZone::max_gain_db),
                         0.0f, 1, Curve::linear, "DB"};
    case KeymapCtl::pan: return ValueSpec{-1.0f, 1.0f, 0.0f, 2, Curve::linear, "", true};
    case KeymapCtl::xfade:
        return ValueSpec{0.0f, static_cast<float>(engine::ZoneLoop::max_crossfade_ms),
                         static_cast<float>(engine::ZoneLoop::default_crossfade_ms), 0, Curve::linear, "MS"};
    default: return ValueSpec{};
    }
}

std::optional<float> keymap_value(const KeymapZone& z, KeymapCtl ctl) noexcept
{
    switch (ctl) {
    case KeymapCtl::key_lo: return static_cast<float>(z.key_lo);
    case KeymapCtl::key_hi: return static_cast<float>(z.key_hi);
    case KeymapCtl::root: return static_cast<float>(z.root_key);
    case KeymapCtl::fine: return static_cast<float>(z.fine_tune_cents);
    case KeymapCtl::vel_lo: return static_cast<float>(z.vel_lo);
    case KeymapCtl::vel_hi: return static_cast<float>(z.vel_hi);
    case KeymapCtl::gain: return static_cast<float>(z.gain_db);
    case KeymapCtl::pan: return static_cast<float>(z.pan);
    case KeymapCtl::xfade: return static_cast<float>(z.loop.crossfade_ms);
    default: return std::nullopt;
    }
}

std::string keymap_value_text(KeymapCtl ctl, float value)
{
    switch (ctl) {
    case KeymapCtl::key_lo:
    case KeymapCtl::key_hi:
    case KeymapCtl::root: return note_name(static_cast<int>(std::lround(value)));
    case KeymapCtl::fine: return fine_text(value);
    case KeymapCtl::vel_lo:
    case KeymapCtl::vel_hi: return pad_number(std::clamp(static_cast<int>(std::lround(value)), 1, 127), 3);
    case KeymapCtl::gain: {
        char buf[24];
        const double g = std::round(static_cast<double>(value) * 10.0) / 10.0;
        std::snprintf(buf, sizeof buf, "%s%.1f DB", g < 0.0 ? "-" : "+", std::abs(g));
        return buf;
    }
    case KeymapCtl::pan: {
        const int p = static_cast<int>(std::lround(static_cast<double>(value) * 100.0));
        return p == 0 ? std::string("C") : std::string(p < 0 ? "L" : "R") + pad_number(std::abs(p), 2);
    }
    case KeymapCtl::xfade: return std::to_string(static_cast<int>(std::lround(value))) + " MS";
    default: return {};
    }
}

std::vector<KeymapZone> set_keymap_value(std::span<const KeymapZone> zones, std::size_t k, KeymapCtl ctl,
                                         float value)
{
    auto out = copy_of(zones);
    if (k >= out.size() || !std::isfinite(value)) {
        return out;
    }
    auto& z = out[k];
    const auto key = [&](int lo, int hi) {
        return static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(value)), lo, hi));
    };
    switch (ctl) {
    case KeymapCtl::key_lo: z.key_lo = key(0, z.key_hi); break;
    case KeymapCtl::key_hi: z.key_hi = key(z.key_lo, 127); break;
    case KeymapCtl::root: z.root_key = key(0, 127); break;
    case KeymapCtl::fine: z.fine_tune_cents = std::round(static_cast<double>(value)); break;
    case KeymapCtl::vel_lo: z.vel_lo = key(1, z.vel_hi); break;
    case KeymapCtl::vel_hi: z.vel_hi = key(z.vel_lo, 127); break;
    case KeymapCtl::gain: z.gain_db = std::round(static_cast<double>(value) * 10.0) / 10.0; break;
    case KeymapCtl::pan: z.pan = std::round(static_cast<double>(value) * 100.0) / 100.0; break;
    case KeymapCtl::xfade: z.loop.crossfade_ms = std::round(static_cast<double>(value)); break;
    default: return out;
    }
    engine::clamp_keymap_zone(z);
    return out;
}

std::vector<KeymapZone> set_keymap_loop(std::span<const KeymapZone> zones, std::size_t k, bool on)
{
    auto out = copy_of(zones);
    if (k < out.size()) {
        auto& l = out[k].loop;
        if (on && !l.on && l.start == 0 && l.end < 0) {
            l.start = out[k].start; // first on: all of S..E
        }
        l.on = on;
    }
    return out;
}

std::vector<KeymapZone> set_keymap_root(std::span<const KeymapZone> zones, std::size_t k, int key)
{
    auto out = copy_of(zones);
    if (k < out.size()) {
        out[k].root_key = static_cast<std::uint8_t>(std::clamp(key, 0, 127));
    }
    return out;
}

std::vector<KeymapZone> replace_keymap_sample(std::span<const KeymapZone> zones, std::size_t k,
                                              std::shared_ptr<const engine::Sample> sample)
{
    auto out = copy_of(zones);
    if (k < out.size() && sample != nullptr) {
        auto& z = out[k];
        z.sample = std::move(sample);
        z.start = 0;
        z.end = -1;
        const double xfade = z.loop.crossfade_ms;
        z.loop = engine::ZoneLoop{};
        z.loop.crossfade_ms = xfade;
        engine::clamp_keymap_zone(z);
    }
    return out;
}

std::string round_robin_text(std::span<const MapTile> tiles, std::size_t k)
{
    const auto t = tile_of_zone(tiles, k);
    if (!t || !tiles[*t].stack()) {
        return "NONE";
    }
    const auto& zs = tiles[*t].zones;
    const auto at = static_cast<std::size_t>(std::find(zs.begin(), zs.end(), static_cast<std::uint16_t>(k)) - zs.begin());
    return "RR " + std::to_string(at + 1) + " OF " + std::to_string(zs.size());
}

std::size_t next_in_stack(std::span<const MapTile> tiles, std::size_t k)
{
    const auto t = tile_of_zone(tiles, k);
    return t ? tap_tile(tiles[*t], k) : k;
}

std::string sample_text(const KeymapZone& zone)
{
    if (zone_missing(zone)) {
        return "MISSING: REPLACE...";
    }
    const auto& s = *zone.sample;
    const double khz = s.sample_rate() / 1000.0;
    char rate[24];
    if (std::abs(khz - std::round(khz)) < 1e-6) {
        std::snprintf(rate, sizeof rate, "%d KHZ", static_cast<int>(std::lround(khz)));
    } else {
        std::snprintf(rate, sizeof rate, "%.1f KHZ", khz);
    }
    return std::string(rate) + (s.channel_count() == 2 ? " ST " : " MONO ") +
           time_text(static_cast<double>(s.frames()) / std::max(1.0, s.sample_rate()));
}

ZoneWave zone_wave(const KeymapZone& zone) noexcept
{
    ZoneWave w;
    if (zone_missing(zone)) {
        return w;
    }
    const auto& s = *zone.sample;
    w.frames = s.frames();
    w.rate = s.sample_rate();
    w.start = std::clamp<std::int64_t>(zone.start, 0, std::max<std::int64_t>(0, w.frames - 1));
    w.end = zone.end < 0 ? w.frames : std::clamp<std::int64_t>(zone.end, w.start + 1, w.frames);
    w.loop = zone.loop.on;
    if (w.loop) {
        w.loop_start = std::clamp<std::int64_t>(zone.loop.start, w.start, w.end - 1);
        w.loop_end = zone.loop.end < 0 ? w.end : std::clamp<std::int64_t>(zone.loop.end, w.loop_start + 1, w.end);
        w.crossfade_frames = std::min(zone.loop.crossfade_ms * w.rate / 1000.0,
                                      static_cast<double>(w.loop_end - w.loop_start));
    }
    return w;
}

// ---------------------------------------------------------------------------
// Editing

namespace {

bool holds_zone(std::span<const std::uint16_t> list, std::size_t z) noexcept
{
    return std::find(list.begin(), list.end(), static_cast<std::uint16_t>(z)) != list.end();
}

// `picked` and every member of their stacks, in zone order.
std::vector<std::uint16_t> with_stacks(std::span<const MapTile> tiles, std::span<const std::uint16_t> picked)
{
    std::vector<std::uint16_t> out;
    for (const auto& t : tiles) {
        bool any = false;
        for (const auto z : t.zones) {
            any = any || holds_zone(picked, z);
        }
        if (any) {
            out.insert(out.end(), t.zones.begin(), t.zones.end());
        }
    }
    for (const auto z : picked) {
        if (!holds_zone(out, z)) {
            out.push_back(z); // not on a tile (tiles of other zones)
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

KeymapEdit refused(std::span<const KeymapZone> zones, std::size_t selected, std::string message)
{
    KeymapEdit r;
    r.zones = copy_of(zones);
    r.selected = selected;
    r.message = std::move(message);
    return r;
}

KeymapZone fresh_zone(const KeymapZone& like, std::shared_ptr<const engine::Sample> sample)
{
    KeymapZone z = like;
    z.sample = std::move(sample);
    z.start = 0;
    z.end = -1;
    const double xfade = like.loop.crossfade_ms;
    z.loop = engine::ZoneLoop{};
    z.loop.crossfade_ms = xfade;
    engine::clamp_keymap_zone(z);
    return z;
}

std::string zones_word(std::size_t n)
{
    return std::to_string(n) + (n == 1 ? " ZONE" : " ZONES");
}

// Splits every zone of `targets` at `at` (key or velocity): lo..at-1 stays,
// at..hi follows it as a new zone. The selected zone keeps its lower half.
KeymapEdit split_at(std::span<const KeymapZone> zones, std::span<const std::uint16_t> targets, std::size_t selected,
                    int at, bool key)
{
    const auto can = [&](const KeymapZone& z) {
        return key ? (at > z.key_lo && at <= z.key_hi) : (at > z.vel_lo && at <= z.vel_hi);
    };
    std::size_t n = 0;
    for (const auto t : targets) {
        n += t < zones.size() && can(zones[t]) ? 1 : 0;
    }
    if (n == 0) {
        return refused(zones, selected, key ? "CAN'T SPLIT: ONE KEY WIDE" : "CAN'T SPLIT: ONE VELOCITY WIDE");
    }
    if (zones.size() + n > engine::Keymap::max_zones) {
        return refused(zones, selected, "CAN'T SPLIT: " + keymap_full_text());
    }
    KeymapEdit r;
    r.ok = true;
    r.zones.reserve(zones.size() + n);
    for (std::size_t i = 0; i < zones.size(); ++i) {
        if (i == selected) {
            r.selected = r.zones.size();
        }
        if (!holds_zone(targets, i) || !can(zones[i])) {
            r.zones.push_back(zones[i]);
            continue;
        }
        KeymapZone lo = zones[i];
        KeymapZone hi = zones[i];
        if (key) {
            lo.key_hi = static_cast<std::uint8_t>(at - 1);
            hi.key_lo = static_cast<std::uint8_t>(at);
        } else {
            lo.vel_hi = static_cast<std::uint8_t>(at - 1);
            hi.vel_lo = static_cast<std::uint8_t>(at);
        }
        r.zones.push_back(lo);
        r.zones.push_back(hi);
    }
    r.message = "SPLIT " + zones_word(n) + (key ? " AT " + note_name(at) + " \xc2\xb7 BOTH KEEP THE SAMPLE AND ROOT"
                                                : " AT VEL " + pad_number(at, 3) + " \xc2\xb7 BOTH KEEP THE SAMPLE");
    return r;
}

} // namespace

std::vector<std::uint16_t> picked_zones(std::span<const KeymapZone> zones, std::span<const MapTile> tiles,
                                        std::size_t selected, KeymapPick pick)
{
    std::vector<std::uint16_t> out;
    if (selected >= zones.size()) {
        return out;
    }
    const auto& s = zones[selected];
    switch (pick) {
    case KeymapPick::layer:
        for (std::size_t i = 0; i < zones.size(); ++i) {
            if (zones[i].vel_lo == s.vel_lo && zones[i].vel_hi == s.vel_hi) {
                out.push_back(static_cast<std::uint16_t>(i));
            }
        }
        break;
    case KeymapPick::stack:
        if (const auto t = tile_of_zone(tiles, selected)) {
            out = tiles[*t].zones;
            std::sort(out.begin(), out.end());
        }
        break;
    case KeymapPick::zone: break;
    }
    if (out.empty()) {
        out.push_back(static_cast<std::uint16_t>(selected));
    }
    return out;
}

bool keymap_group_ctl(KeymapCtl ctl) noexcept
{
    return ctl == KeymapCtl::gain || ctl == KeymapCtl::pan || ctl == KeymapCtl::fine || ctl == KeymapCtl::xfade;
}

bool keymap_zone_only(KeymapCtl ctl) noexcept
{
    switch (ctl) {
    case KeymapCtl::key_lo:
    case KeymapCtl::key_hi:
    case KeymapCtl::root:
    case KeymapCtl::set_root:
    case KeymapCtl::vel_lo:
    case KeymapCtl::vel_hi: return true;
    default: return false;
    }
}

std::vector<KeymapZone> group_keymap_value(std::span<const KeymapZone> base, std::span<const std::uint16_t> picked,
                                           std::size_t selected, KeymapCtl ctl, float value)
{
    auto out = set_keymap_value(base, selected, ctl, value);
    if (!keymap_group_ctl(ctl) || selected >= base.size()) {
        return out;
    }
    const double offset = static_cast<double>(*keymap_value(out[selected], ctl)) -
                          static_cast<double>(*keymap_value(base[selected], ctl));
    for (const auto p : picked) {
        if (p == selected || p >= out.size()) {
            continue;
        }
        auto& z = out[p];
        const auto& b = base[p];
        switch (ctl) {
        case KeymapCtl::gain: z.gain_db = std::round((b.gain_db + offset) * 10.0) / 10.0; break;
        case KeymapCtl::pan: z.pan = std::round((b.pan + offset) * 100.0) / 100.0; break;
        case KeymapCtl::fine: z.fine_tune_cents = std::round(b.fine_tune_cents + offset); break;
        case KeymapCtl::xfade:
            z.loop.crossfade_ms = std::clamp(std::round(b.loop.crossfade_ms + offset), 0.0,
                                             engine::ZoneLoop::max_crossfade_ms);
            break;
        default: break;
        }
        engine::clamp_keymap_zone(z); // gain, pan and fine to their ranges
    }
    return out;
}

SwitchState varispeed_state(std::span<const KeymapZone> zones, std::span<const std::uint16_t> picked) noexcept
{
    bool any_on = false;
    bool any_off = false;
    for (const auto p : picked) {
        if (p < zones.size()) {
            (zones[p].varispeed ? any_on : any_off) = true;
        }
    }
    return any_on && any_off ? SwitchState::mixed : any_on ? SwitchState::on : SwitchState::off;
}

std::vector<KeymapZone> set_keymap_varispeed(std::span<const KeymapZone> zones, std::span<const std::uint16_t> picked,
                                             bool on)
{
    auto out = copy_of(zones);
    for (const auto p : picked) {
        if (p < out.size()) {
            out[p].varispeed = on;
        }
    }
    return out;
}

std::string varispeed_text(bool on, std::size_t zones)
{
    const std::string n = std::to_string(zones) + (zones == 1 ? " ZONE" : " ZONES");
    return on ? "VARISPEED ON \xc2\xb7 " + n + " PLAY" + (zones == 1 ? "S" : "") + " LIKE TAPE, NO CACHED KEYS"
              : "VARISPEED OFF \xc2\xb7 " + n + " \xc2\xb7 KEYS BETWEEN ROOTS FROM THE CACHE";
}

std::string keymap_full_text()
{
    return "THE KEYMAP IS FULL: " + std::to_string(engine::Keymap::max_zones) + " ZONES";
}

ZoneEdge hit_edge(const Rect& map, const KeyView& view, const VelScale& scale, const MapTile& tile, int x,
                  int y) noexcept
{
    const auto r = tile_rect(map, view, scale, tile);
    if (!r) {
        return ZoneEdge::none;
    }
    constexpr int half = edge_grab / 2;
    ZoneEdge best = ZoneEdge::none;
    int dist = half + 1;
    const auto consider = [&](ZoneEdge e, int d, bool shown) {
        if (shown && d < dist) {
            dist = d;
            best = e;
        }
    };
    const bool in_y = y >= r->y && y < r->bottom();
    const bool in_x = x >= r->x && x < r->right();
    // An edge cut off by the view isn't there to grab.
    consider(ZoneEdge::key_lo, std::abs(x - r->x), in_y && tile.key_lo >= view.first);
    consider(ZoneEdge::key_hi, std::abs(x - r->right()), in_y && tile.key_hi <= view.last());
    consider(ZoneEdge::vel_hi, std::abs(y - r->y), in_x);
    consider(ZoneEdge::vel_lo, std::abs(y - r->bottom()), in_x);
    return dist <= half ? best : ZoneEdge::none;
}

int vel_at(const Rect& map, const VelScale& scale, int y) noexcept
{
    int best = 0;
    double dist = 1e9;
    for (int v = 0; v <= 127; ++v) {
        const double d = std::abs(vel_y(map, scale, v) - static_cast<double>(y));
        if (d < dist) {
            dist = d;
            best = v;
        }
    }
    return best;
}

int edge_value_at(const Rect& map, const KeyView& view, const VelScale& scale, ZoneEdge edge, int x, int y) noexcept
{
    switch (edge) {
    case ZoneEdge::key_lo:
    case ZoneEdge::key_hi: {
        // The nearest key boundary: boundary b is key b's left edge.
        const double f = map.w > 0 ? static_cast<double>(x - map.x) * view.count / map.w : 0.0;
        const int b = std::clamp(view.first + static_cast<int>(std::lround(f)), 0, 128);
        return edge == ZoneEdge::key_lo ? std::min(b, 127) : std::max(b - 1, 0);
    }
    case ZoneEdge::vel_lo:
    case ZoneEdge::vel_hi: {
        // The bands' edges within vel_snap_px, else the nearest velocity.
        int v = vel_at(map, scale, y);
        double dist = vel_snap_px + 0.5;
        for (const int e : scale.edges) {
            const double d = std::abs(vel_y(map, scale, e) - static_cast<double>(y));
            if (d < dist) {
                dist = d;
                v = e;
            }
        }
        // The top is v; the bottom's edge v is one under Vel Lo.
        return edge == ZoneEdge::vel_hi ? std::clamp(v, 1, 127) : std::clamp(v + 1, 1, 127);
    }
    case ZoneEdge::none: break;
    }
    return 0;
}

std::vector<KeymapZone> drag_zone_edge(std::span<const KeymapZone> base, std::span<const std::uint16_t> members,
                                       ZoneEdge edge, int value)
{
    auto out = copy_of(base);
    for (const auto m : members) {
        if (m >= out.size()) {
            continue;
        }
        auto& z = out[m];
        switch (edge) {
        case ZoneEdge::key_lo: z.key_lo = static_cast<std::uint8_t>(std::clamp(value, 0, static_cast<int>(z.key_hi))); break;
        case ZoneEdge::key_hi: z.key_hi = static_cast<std::uint8_t>(std::clamp(value, static_cast<int>(z.key_lo), 127)); break;
        case ZoneEdge::vel_lo: z.vel_lo = static_cast<std::uint8_t>(std::clamp(value, 1, static_cast<int>(z.vel_hi))); break;
        case ZoneEdge::vel_hi: z.vel_hi = static_cast<std::uint8_t>(std::clamp(value, static_cast<int>(z.vel_lo), 127)); break;
        case ZoneEdge::none: break;
        }
    }
    return out;
}

std::string edge_text(ZoneEdge edge, int value)
{
    switch (edge) {
    case ZoneEdge::key_lo: return "KEY LO " + note_name(value);
    case ZoneEdge::key_hi: return "KEY HI " + note_name(value);
    case ZoneEdge::vel_lo: return "VEL LO " + pad_number(value, 3);
    case ZoneEdge::vel_hi: return "VEL HI " + pad_number(value, 3);
    case ZoneEdge::none: break;
    }
    return {};
}

Rect zone_tab_rect(const Rect& tabs, const Rect& wave, std::int64_t frames, double frame) noexcept
{
    const int cx = static_cast<int>(std::lround(frame_x(wave, std::max<std::int64_t>(1, frames), frame)));
    const int x = std::clamp(cx - edge_grab / 2, tabs.x, std::max(tabs.x, tabs.right() - edge_grab));
    return Rect{x, tabs.y, edge_grab, tabs.h};
}

ZoneMarker hit_zone_tab(const Rect& tabs, const Rect& wave, const ZoneWave& w, int x, int y) noexcept
{
    if (w.frames <= 0) {
        return ZoneMarker::none;
    }
    // 44 px tall: the row and the wave's bottom 16 px.
    const int top = tabs.bottom() - edge_grab;
    if (y < top || y >= tabs.bottom()) {
        return ZoneMarker::none;
    }
    ZoneMarker best = ZoneMarker::none;
    int dist = edge_grab;
    const auto consider = [&](ZoneMarker m, std::int64_t frame) {
        const auto r = zone_tab_rect(tabs, wave, w.frames, static_cast<double>(frame));
        if (x < r.x || x >= r.right()) {
            return;
        }
        const int d = std::abs(x - (r.x + r.w / 2));
        if (d < dist || (d == dist && (m == ZoneMarker::loop_start || m == ZoneMarker::loop_end))) {
            dist = d;
            best = m;
        }
    };
    consider(ZoneMarker::start, w.start);
    consider(ZoneMarker::end, w.end);
    if (w.loop) {
        consider(ZoneMarker::loop_start, w.loop_start);
        consider(ZoneMarker::loop_end, w.loop_end);
    }
    return best;
}

std::int64_t wave_frame_at(const Rect& wave, const ZoneWave& w, int x) noexcept
{
    const double f = x_frame(wave, std::max<std::int64_t>(1, w.frames), static_cast<double>(x));
    return std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(f)), 0, w.frames);
}

std::vector<KeymapZone> drag_zone_marker(std::span<const KeymapZone> zones, std::size_t k, ZoneMarker marker,
                                         std::int64_t frame)
{
    auto out = copy_of(zones);
    if (k >= out.size() || zone_missing(out[k])) {
        return out;
    }
    auto& z = out[k];
    const auto w = zone_wave(z);
    const std::int64_t frames = w.frames;
    switch (marker) {
    case ZoneMarker::start: {
        // With the loop on, S stays a loop's length before its end.
        const std::int64_t hi = w.loop ? w.loop_end - min_loop_frames : w.end - 1;
        z.start = std::clamp<std::int64_t>(frame, 0, std::max<std::int64_t>(0, hi));
        if (w.loop && z.loop.start < z.start) {
            z.loop.start = z.start;
        }
        break;
    }
    case ZoneMarker::end: {
        const std::int64_t lo = w.loop ? w.loop_start + min_loop_frames : w.start + 1;
        const std::int64_t e = std::clamp<std::int64_t>(frame, std::min(lo, frames), frames);
        z.end = e >= frames && z.start == 0 ? -1 : e;
        if (w.loop && z.loop.end >= 0 && z.loop.end > e) {
            z.loop.end = e;
        }
        break;
    }
    case ZoneMarker::loop_start:
        if (w.loop) {
            z.loop.start = std::clamp<std::int64_t>(frame, w.start, std::max(w.start, w.loop_end - min_loop_frames));
        }
        break;
    case ZoneMarker::loop_end:
        if (w.loop) {
            const std::int64_t e = std::clamp<std::int64_t>(frame, std::min(w.loop_start + min_loop_frames, w.end), w.end);
            z.loop.end = e;
        }
        break;
    case ZoneMarker::none: break;
    }
    engine::clamp_keymap_zone(z);
    return out;
}

std::string_view zone_marker_name(ZoneMarker marker) noexcept
{
    switch (marker) {
    case ZoneMarker::start: return "START";
    case ZoneMarker::end: return "END";
    case ZoneMarker::loop_start: return "LOOP START";
    case ZoneMarker::loop_end: return "LOOP END";
    case ZoneMarker::none: break;
    }
    return {};
}

KeymapEdit add_keymap_zone(std::span<const KeymapZone> zones, int key, std::shared_ptr<const engine::Sample> sample)
{
    const std::size_t sel = zones.empty() ? 0 : zones.size() - 1;
    if (sample == nullptr) {
        return refused(zones, sel, "CAN'T ADD: NO SAMPLE");
    }
    if (zones.size() >= engine::Keymap::max_zones) {
        return refused(zones, sel, "CAN'T ADD: " + keymap_full_text());
    }
    key = std::clamp(key, 0, 127);
    KeymapZone z;
    z.key_lo = z.key_hi = z.root_key = static_cast<std::uint8_t>(key);
    z.vel_lo = 1;
    z.vel_hi = 127;
    z = fresh_zone(z, std::move(sample));
    KeymapEdit r;
    r.ok = true;
    r.zones = copy_of(zones);
    r.zones.push_back(z);
    r.selected = r.zones.size() - 1;
    std::size_t over = 0;
    for (std::size_t i = 0; i + 1 < r.zones.size(); ++i) {
        const auto& o = r.zones[i];
        over += key >= o.key_lo && key <= o.key_hi ? 1 : 0;
    }
    r.message = "ADDED A ZONE ON " + note_name(key) + " \xc2\xb7 VEL 001-127 \xc2\xb7 ROOT " + note_name(key) +
                (over > 0 ? " \xc2\xb7 OVERLAP HATCHED" : "");
    return r;
}

KeymapEdit add_round_robin(std::span<const KeymapZone> zones, std::size_t k, std::shared_ptr<const engine::Sample> sample)
{
    if (k >= zones.size() || sample == nullptr) {
        return refused(zones, std::min(k, zones.empty() ? 0 : zones.size() - 1), "CAN'T ADD AS RR: NO SAMPLE");
    }
    if (zones.size() >= engine::Keymap::max_zones) {
        return refused(zones, k, "CAN'T ADD AS RR: " + keymap_full_text());
    }
    KeymapEdit r;
    r.ok = true;
    r.zones = copy_of(zones);
    std::uint32_t group = zones[k].group;
    if (group == 0) {
        std::uint32_t top = 0;
        for (const auto& z : zones) {
            top = std::max(top, z.group);
        }
        group = std::min(top + 1, KeymapZone::max_group);
        r.zones[k].group = group;
    }
    // After the stack's last member (the zones of the group with k's ranges).
    std::size_t last = k;
    for (std::size_t i = 0; i < zones.size(); ++i) {
        if (zones[i].group == group && same_ranges(zones[i], zones[k])) {
            last = std::max(last, i);
        }
    }
    auto z = fresh_zone(zones[k], std::move(sample));
    z.group = group;
    r.zones.insert(r.zones.begin() + static_cast<std::ptrdiff_t>(last + 1), z);
    r.selected = last + 1;
    std::size_t members = 0;
    for (const auto& q : r.zones) {
        members += q.group == group && same_ranges(q, z) ? 1 : 0;
    }
    r.message = "ADDED AS ROUND ROBIN " + std::to_string(members) + " OF " + std::to_string(members) + " \xc2\xb7 " +
                key_range_text(z.key_lo, z.key_hi) + " VEL " + vel_band_text(VelBand{z.vel_lo, z.vel_hi});
    return r;
}

KeymapEdit split_keymap_key(std::span<const KeymapZone> zones, std::span<const MapTile> tiles,
                            std::span<const std::uint16_t> picked, std::size_t selected, std::optional<int> key)
{
    if (selected >= zones.size()) {
        return refused(zones, 0, "CAN'T SPLIT: NO ZONE");
    }
    const auto& s = zones[selected];
    int at = (s.key_lo + s.key_hi + 1) / 2;
    if (key && *key > s.key_lo && *key <= s.key_hi) {
        at = *key;
    }
    return split_at(zones, with_stacks(tiles, picked), selected, at, true);
}

KeymapEdit split_keymap_vel(std::span<const KeymapZone> zones, std::span<const MapTile> tiles,
                            std::span<const std::uint16_t> picked, std::size_t selected, std::optional<int> vel)
{
    if (selected >= zones.size()) {
        return refused(zones, 0, "CAN'T SPLIT: NO ZONE");
    }
    const auto& s = zones[selected];
    int at = (s.vel_lo + s.vel_hi + 1) / 2;
    if (vel && *vel > s.vel_lo && *vel <= s.vel_hi) {
        at = *vel;
    }
    return split_at(zones, with_stacks(tiles, picked), selected, at, false);
}

KeymapEdit merge_keymap_next(std::span<const KeymapZone> zones, std::span<const MapTile> tiles, std::size_t selected)
{
    if (selected >= zones.size()) {
        return refused(zones, 0, "NOTHING TO MERGE");
    }
    const auto partner = [&](std::size_t m, bool keys, const std::vector<std::size_t>& taken) -> std::optional<std::size_t> {
        const auto& a = zones[m];
        const auto order = zone_order(zones);
        for (const auto i : order) {
            if (i == m || std::find(taken.begin(), taken.end(), i) != taken.end()) {
                continue;
            }
            const auto& b = zones[i];
            if (b.sample != a.sample || b.group != a.group) {
                continue;
            }
            const bool adjacent = keys ? (b.vel_lo == a.vel_lo && b.vel_hi == a.vel_hi && b.key_lo == a.key_hi + 1)
                                       : (b.key_lo == a.key_lo && b.key_hi == a.key_hi && b.vel_lo == a.vel_hi + 1);
            if (adjacent) {
                return i;
            }
        }
        return std::nullopt;
    };
    bool keys = true;
    if (!partner(selected, true, {})) {
        keys = false;
        if (!partner(selected, false, {})) {
            return refused(zones, selected, "NOTHING TO MERGE: NO NEXT ZONE WITH THE SAME SAMPLE");
        }
    }
    // The selected zone's stack merges member by member.
    std::vector<std::uint16_t> members{static_cast<std::uint16_t>(selected)};
    if (const auto t = tile_of_zone(tiles, selected)) {
        members = tiles[*t].zones;
    }
    std::vector<std::size_t> drop;
    std::vector<std::pair<std::size_t, std::size_t>> pairs;
    for (const auto m : members) {
        if (std::find(drop.begin(), drop.end(), m) != drop.end()) {
            continue;
        }
        std::vector<std::size_t> taken = drop;
        for (const auto q : members) {
            taken.push_back(q);
        }
        if (const auto p = partner(m, keys, taken)) {
            pairs.emplace_back(m, *p);
            drop.push_back(*p);
        }
    }
    auto merged = copy_of(zones);
    for (const auto& [m, p] : pairs) {
        if (keys) {
            merged[m].key_hi = zones[p].key_hi;
        } else {
            merged[m].vel_hi = zones[p].vel_hi;
        }
    }
    KeymapEdit r;
    r.ok = true;
    for (std::size_t i = 0; i < merged.size(); ++i) {
        if (std::find(drop.begin(), drop.end(), i) != drop.end()) {
            continue;
        }
        if (i == selected) {
            r.selected = r.zones.size();
        }
        r.zones.push_back(merged[i]);
    }
    const auto& s = r.zones[r.selected];
    r.message = "MERGED " + zones_word(pairs.size() * 2) + " \xc2\xb7 " + key_range_text(s.key_lo, s.key_hi) + " VEL " +
                vel_band_text(VelBand{s.vel_lo, s.vel_hi}) + " \xc2\xb7 ROOT " + note_name(s.root_key);
    return r;
}

KeymapEdit delete_keymap_zones(std::span<const KeymapZone> zones, std::span<const std::uint16_t> picked,
                               std::size_t selected)
{
    std::size_t n = 0;
    for (std::size_t i = 0; i < zones.size(); ++i) {
        n += holds_zone(picked, i) ? 1 : 0;
    }
    if (n == 0) {
        return refused(zones, selected, "NOTHING TO DELETE");
    }
    if (n >= zones.size()) {
        return refused(zones, selected, "CAN'T DELETE: A KEYMAP KEEPS ONE ZONE");
    }
    // The next zone in the order that stays.
    const auto order = zone_order(zones);
    const auto at = std::find(order.begin(), order.end(), static_cast<std::uint16_t>(selected));
    std::size_t next = 0;
    const std::size_t from = at == order.end() ? 0 : static_cast<std::size_t>(at - order.begin());
    for (std::size_t d = 1; d <= order.size(); ++d) {
        const auto c = order[(from + d) % order.size()];
        if (!holds_zone(picked, c)) {
            next = c;
            break;
        }
    }
    KeymapEdit r;
    r.ok = true;
    for (std::size_t i = 0; i < zones.size(); ++i) {
        if (holds_zone(picked, i)) {
            continue;
        }
        if (i == next) {
            r.selected = r.zones.size();
        }
        r.zones.push_back(zones[i]);
    }
    r.message = "DELETED " + zones_word(n) + " \xc2\xb7 CTRL+Z BRINGS " + (n == 1 ? "IT" : "THEM") + " BACK";
    return r;
}

std::string delete_armed_text(std::size_t count)
{
    return "DELETE " + zones_word(count) + "? TAP AGAIN";
}

// ---------------------------------------------------------------------------
// The set's UNDO (issue #457)

UndoTag keymap_undo_tag(KeymapCtl ctl, std::size_t track, engine::SoundSlot slot, std::uint64_t gesture)
{
    std::string what = "KEYMAP ";
    switch (ctl) {
    case KeymapCtl::sample: what += "REPLACE"; break;
    case KeymapCtl::add: what += "ADD ZONE"; break;
    case KeymapCtl::split_key: what += "SPLIT KEY"; break;
    case KeymapCtl::split_vel: what += "SPLIT VEL"; break;
    default:
        for (const char c : keymap_ctl_spec(ctl).label) {
            what += static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
        }
        break;
    }
    UndoTag tag;
    tag.label = sound_undo_label(what, track, slot);
    if (keymap_ctl_spec(ctl).kind == CtlKind::tile) {
        tag.merge = merge_key("keymap.knob", track, static_cast<std::uint64_t>(slot) << 8 | idx(ctl), gesture);
    }
    return tag;
}

UndoTag keymap_edge_undo_tag(ZoneEdge edge, std::size_t track, engine::SoundSlot slot, std::uint64_t gesture)
{
    const char* what = edge == ZoneEdge::key_lo   ? "KEYMAP KEY LO"
                       : edge == ZoneEdge::key_hi ? "KEYMAP KEY HI"
                       : edge == ZoneEdge::vel_lo ? "KEYMAP VEL LO"
                       : edge == ZoneEdge::vel_hi ? "KEYMAP VEL HI"
                                                  : "KEYMAP";
    return {sound_undo_label(what, track, slot),
            merge_key("keymap.edge", track, static_cast<std::uint64_t>(slot), gesture)};
}

UndoTag keymap_marker_undo_tag(ZoneMarker marker, std::size_t track, engine::SoundSlot slot, std::uint64_t gesture)
{
    return {sound_undo_label("KEYMAP " + std::string(zone_marker_name(marker)), track, slot),
            merge_key("keymap.marker", track, static_cast<std::uint64_t>(slot), gesture)};
}

UndoTag keymap_add_undo_tag(bool round_robin, std::size_t track, engine::SoundSlot slot)
{
    return {sound_undo_label(round_robin ? "KEYMAP ADD AS RR" : "KEYMAP ADD ZONE", track, slot), 0};
}

// ---------------------------------------------------------------------------
// Text

std::string keymap_title(engine::SoundSlot slot, std::string_view name, std::size_t zones, bool compact)
{
    std::string out = slot == engine::SoundSlot::b ? "B" : "A";
    out += dot;
    out += "KEYMAP";
    if (!name.empty()) {
        out += dot;
        out += name;
    }
    out += dot;
    out += std::to_string(zones);
    if (compact) {
        out += " Z";
    } else {
        out += zones == 1 ? " ZONE OF " : " ZONES OF ";
        out += std::to_string(engine::Keymap::max_zones);
    }
    return out;
}

std::string keymap_info(std::size_t overlaps, std::size_t missing, bool compact)
{
    std::string out = compact ? "SPEED 1" : "SPEED 1: NO STRETCH, SLICES OR WARP";
    out += dot;
    if (overlaps == 0) {
        out += "NO OVERLAPS";
    } else {
        out += std::to_string(overlaps) + (overlaps == 1 ? " OVERLAP" : " OVERLAPS");
        if (!compact) {
            out += " (HATCHED)";
        }
    }
    if (missing > 0) {
        out += dot;
        out += std::to_string(missing);
        out += compact ? " MISSING" : (missing == 1 ? " SAMPLE MISSING" : " SAMPLES MISSING");
    }
    return out;
}

ZoneReadout zone_readout(std::span<const KeymapZone> zones, std::span<const MapTile> tiles,
                         std::span<const Overlap> overlaps, std::size_t k)
{
    ZoneReadout r;
    if (k >= zones.size()) {
        return r;
    }
    const auto& z = zones[k];
    r.text = "ZONE " + pad_number(static_cast<int>(zone_position(zones, k)), 3) + "/" +
             pad_number(static_cast<int>(zones.size()), 3);
    r.text += dot;
    r.text += key_range_text(z.key_lo, z.key_hi);
    r.text += dot;
    r.text += "VEL " + vel_band_text(VelBand{z.vel_lo, z.vel_hi});
    r.text += dot;
    r.text += "ROOT " + note_name(z.root_key) + " " + fine_text(z.fine_tune_cents);
    r.text += dot;
    r.text += z.loop.on ? "LOOP ON" : "LOOP OFF";
    if (z.varispeed) {
        r.text += dot;
        r.text += varispeed_readout;
    }
    if (const auto t = tile_of_zone(tiles, k)) {
        for (const auto& o : overlaps) {
            if (o.a == *t || o.b == *t) {
                r.text += dot;
                r.text += "OVERLAPS " + key_range_text(o.key_lo, o.key_hi);
                break;
            }
        }
    }
    if (zone_missing(z)) {
        r.warning = std::string(dot) + "SAMPLE MISSING: REPLACE...";
    }
    return r;
}

// ---------------------------------------------------------------------------
// Republishing

const engine::Keymap* edited_keymap(const engine::SamplerZone& zone, engine::SoundSlot slot) noexcept
{
    return engine::keymap_of(zone, slot);
}

engine::SamplerZone with_keymap(const engine::SamplerZone& zone, engine::SoundSlot slot,
                                std::vector<KeymapZone> zones)
{
    auto km = engine::Keymap::make(std::move(zones));
    if (km == nullptr) {
        return zone;
    }
    engine::SamplerZone out = zone;
    if (slot == engine::SoundSlot::b) {
        out.b.keymap = std::move(km);
    } else {
        out.keymap = std::move(km);
    }
    return out;
}

// ---------------------------------------------------------------------------
// MIDI learn

std::string keymap_action_name(KeymapCtl ctl)
{
    return "keymap_" + std::string(keymap_ctl_spec(ctl).name);
}

std::optional<KeymapAction> parse_keymap_action(std::string_view name)
{
    if (name == keymap_edit_action) {
        return KeymapAction{};
    }
    if (!name.starts_with("keymap_")) {
        return std::nullopt;
    }
    const auto rest = name.substr(7);
    for (const auto& s : specs) {
        if (s.name == rest) {
            return KeymapAction{s.id};
        }
    }
    return std::nullopt;
}

bool is_keymap_value_action(std::string_view name)
{
    const auto a = parse_keymap_action(name);
    return a && a->ctl && keymap_ctl_spec(*a->ctl).kind == CtlKind::tile;
}

std::vector<std::string> keymap_action_names()
{
    std::vector<std::string> out{std::string(keymap_edit_action)};
    for (const auto& s : specs) {
        out.push_back(keymap_action_name(s.id));
    }
    return out;
}

// ---------------------------------------------------------------------------
// Debug

void demo_keymap_state(ViewState& state, const engine::SamplerZone& zone, std::size_t track, double now_ms)
{
    auto& p = state.playheads;
    p.count = 0;
    const auto* km = engine::keymap_of(zone, engine::SoundSlot::a);
    if (km == nullptr || km->size() == 0) {
        return;
    }
    const auto zones = km->zones();
    // A chord of three zones of the second layer, moving on every 600 ms; a
    // fourth zone of the top layer every other step.
    const auto step = static_cast<std::size_t>(std::max(0.0, now_ms) / 600.0);
    const std::size_t ranges = std::max<std::size_t>(1, zones.size() / 4);
    std::vector<std::size_t> playing;
    for (std::size_t n = 0; n < 3; ++n) {
        playing.push_back(((step + n * 3) % ranges) * 4 + 1);
    }
    if (step % 2 == 0) {
        playing.push_back(((step + 5) % ranges) * 4 + 3);
    }
    for (const auto zi : playing) {
        if (zi >= zones.size() || p.count >= p.shown.size()) {
            continue;
        }
        const auto& z = zones[zi];
        const double frames = z.sample != nullptr ? static_cast<double>(z.sample->frames()) : 1.0;
        Playhead& h = p.shown[p.count++];
        h = {};
        h.position = std::fmod(now_ms / 1000.0 * 48000.0, std::max(1.0, frames));
        h.slot = static_cast<std::uint16_t>(p.count);
        h.track = static_cast<std::uint8_t>(track);
        h.note = static_cast<std::uint8_t>(std::min(127, z.root_key + 0));
        h.keymap_zone = static_cast<std::int16_t>(zi);
    }
}

} // namespace pun::ui
