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
    default: return {};
    }
}

// ---------------------------------------------------------------------------
// Layout

std::string_view keymap_page_name(KeymapPage page) noexcept
{
    return page == KeymapPage::shared ? "SHARED" : "ZONE";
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
        for (const auto& [c, width] : std::initializer_list<std::pair<KeymapCtl, int>>{
                 {KeymapCtl::prev, 88}, {KeymapCtl::next, 88}, {KeymapCtl::follow, 104},
                 {KeymapCtl::audition, 112}, {KeymapCtl::aud_vel, 96}}) {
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
            } else {
                for (const auto c : {KeymapCtl::set_root, KeymapCtl::play_range, KeymapCtl::round_robin,
                                     KeymapCtl::loop, KeymapCtl::xfade}) {
                    put(c, 1);
                }
                put(KeymapCtl::sample, 2);
            }
        }
        return l;
    }

    // Wide: the wave beside the fields' grid, the actions, the shared row.
    // The fields keep at least 100 px a column.
    const int wave_w = std::clamp(cw - k::column_gap - k::field_columns * 100, 0, k::wave_w_wide);
    const int box_h = std::max(wave_box, fields_h);
    l.wave = Rect{x0, y, wave_w, box_h - k::tabs_h - k::readout_h};
    l.tabs = Rect{x0, l.wave.bottom(), wave_w, k::tabs_h};
    l.readout = Rect{x0, l.tabs.bottom(), wave_w, k::readout_h};
    {
        const int gx = x0 + wave_w + k::column_gap;
        const int gw = std::max(0, right - gx);
        const int col = (gw - (k::field_columns - 1) * k::gap) / k::field_columns;
        const std::array<std::array<KeymapCtl, 5>, 3> grid{{
            {KeymapCtl::key_lo, KeymapCtl::key_hi, KeymapCtl::root, KeymapCtl::fine, KeymapCtl::set_root},
            {KeymapCtl::vel_lo, KeymapCtl::vel_hi, KeymapCtl::gain, KeymapCtl::pan, KeymapCtl::play_range},
            {KeymapCtl::round_robin, KeymapCtl::loop, KeymapCtl::xfade, KeymapCtl::sample, KeymapCtl::count},
        }};
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < k::field_columns; ++c) {
                const auto ctl = grid[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)];
                if (ctl == KeymapCtl::count) {
                    continue;
                }
                const int n = ctl == KeymapCtl::sample ? 2 : 1;
                set(ctl, Rect{gx + c * (col + k::gap), y + r * (k::row_h + k::gap), n * col + (n - 1) * k::gap,
                              k::row_h});
            }
        }
    }
    y += box_h + k::gap;
    int x = x0;
    for (const auto& [c, width] : std::initializer_list<std::pair<KeymapCtl, int>>{
             {KeymapCtl::prev, 96}, {KeymapCtl::next, 96}, {KeymapCtl::follow, 120},
             {KeymapCtl::audition, 116}, {KeymapCtl::aud_vel, 104}}) {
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
