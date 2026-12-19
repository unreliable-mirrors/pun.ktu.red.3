// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/tracks_row.hpp>

#include <pun/ui/note_name.hpp>
#include <pun/ui/shape_controls.hpp> // osc_wave_name (issue #169)
#include <pun/ui/top_bar.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>

namespace pun::ui {

namespace {

std::string two_digits(std::size_t n)
{
    std::string s = std::to_string(n);
    return s.size() < 2 ? "0" + s : s;
}

} // namespace

// ---------------------------------------------------------------------------
// TrackList

TrackList::TrackList(std::size_t engine_tracks, std::size_t initial) : capacity_(std::min(engine_tracks, max_tracks))
{
    for (std::size_t i = 0; i < max_tracks; ++i) {
        colours_[i] = static_cast<std::uint8_t>(i % tracks::colours);
    }
    for (std::size_t i = 0; i < std::min(initial, capacity_); ++i) {
        order_.push_back(i);
    }
}

std::size_t TrackList::engine_track(std::size_t position) const noexcept
{
    return position < order_.size() ? order_[position] : max_tracks;
}

std::optional<std::size_t> TrackList::position_of(std::size_t engine_track) const noexcept
{
    const auto it = std::find(order_.begin(), order_.end(), engine_track);
    if (it == order_.end()) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(it - order_.begin());
}

std::uint8_t TrackList::free_colour() const noexcept
{
    std::array<bool, tracks::colours> used{};
    for (const auto t : order_) {
        used[colours_[t] % tracks::colours] = true;
    }
    for (std::size_t c = 0; c < tracks::colours; ++c) {
        if (!used[c]) {
            return static_cast<std::uint8_t>(c);
        }
    }
    return static_cast<std::uint8_t>(order_.size() % tracks::colours); // all used: repeat in turn
}

std::optional<std::size_t> TrackList::add()
{
    for (std::size_t t = 0; t < capacity_; ++t) {
        if (!position_of(t)) {
            return enable(t);
        }
    }
    return std::nullopt;
}

std::optional<std::size_t> TrackList::enable(std::size_t engine_track)
{
    if (engine_track >= capacity_) {
        return std::nullopt;
    }
    if (const auto p = position_of(engine_track)) {
        return p;
    }
    colours_[engine_track] = free_colour();
    order_.push_back(engine_track);
    ++serial_;
    return order_.size() - 1;
}

std::optional<std::size_t> TrackList::free_track() const noexcept
{
    for (std::size_t t = 0; t < capacity_; ++t) {
        if (!position_of(t)) {
            return t;
        }
    }
    return std::nullopt;
}

std::optional<std::size_t> TrackList::insert_after(std::size_t position, std::size_t engine_track)
{
    if (engine_track >= capacity_ || position_of(engine_track)) {
        return std::nullopt;
    }
    const std::size_t at = std::min(position + 1, order_.size());
    colours_[engine_track] = free_colour();
    order_.insert(order_.begin() + static_cast<std::ptrdiff_t>(at), engine_track);
    ++serial_;
    return at;
}

bool TrackList::remove(std::size_t position)
{
    if (position >= order_.size()) {
        return false;
    }
    names_[order_[position]].clear();
    order_.erase(order_.begin() + static_cast<std::ptrdiff_t>(position));
    ++serial_;
    return true;
}

std::optional<std::size_t> TrackList::move(std::size_t position, int direction)
{
    if (position >= order_.size() || direction == 0) {
        return std::nullopt;
    }
    if (direction < 0 && position == 0) {
        return std::nullopt;
    }
    const std::size_t to = direction < 0 ? position - 1 : position + 1;
    if (to >= order_.size()) {
        return std::nullopt;
    }
    std::swap(order_[position], order_[to]);
    ++serial_;
    return to;
}

void TrackList::set_order(const std::vector<std::size_t>& order)
{
    std::vector<std::size_t> next;
    for (const std::size_t t : order) {
        if (t < capacity_ && std::find(next.begin(), next.end(), t) == next.end()) {
            next.push_back(t);
        }
    }
    if (next == order_) {
        return;
    }
    for (const std::size_t t : order_) {
        if (std::find(next.begin(), next.end(), t) == next.end()) {
            names_[t].clear(); // taken off: its name goes (remove)
        }
    }
    order_ = std::move(next);
    ++serial_;
}

void TrackList::rename(std::size_t engine_track, std::string name)
{
    if (engine_track < max_tracks && names_[engine_track] != name) {
        names_[engine_track] = std::move(name);
        ++serial_;
    }
}

std::string TrackList::name(std::size_t position) const
{
    const auto t = engine_track(position);
    if (t < max_tracks && !names_[t].empty()) {
        return names_[t];
    }
    return "TRACK " + track_number(position);
}

bool TrackList::renamed(std::size_t engine_track) const noexcept
{
    return engine_track < max_tracks && !names_[engine_track].empty();
}

const std::string& TrackList::custom_name(std::size_t engine_track) const noexcept
{
    static const std::string none;
    return engine_track < max_tracks ? names_[engine_track] : none;
}

void TrackList::set_colour(std::size_t engine_track, std::uint8_t colour) noexcept
{
    if (engine_track < max_tracks) {
        const auto c = static_cast<std::uint8_t>(colour % tracks::colours);
        if (colours_[engine_track] != c) {
            colours_[engine_track] = c;
            ++serial_;
        }
    }
}

std::uint8_t TrackList::colour(std::size_t engine_track) const noexcept
{
    return engine_track < max_tracks ? colours_[engine_track] : 0;
}

std::string track_number(std::size_t position)
{
    return two_digits(position + 1);
}

std::string cut_name(const std::string& name, std::size_t max)
{
    if (name.size() <= max || max < 4) {
        return name;
    }
    return name.substr(0, max - 3) + "...";
}

// ---------------------------------------------------------------------------
// DUPLICATE (issue #233)

std::string duplicate_name(const TrackList& list, std::size_t position)
{
    const std::string original = list.name(position);
    const auto taken = [&](const std::string& name) {
        for (std::size_t p = 0; p < list.count(); ++p) {
            if (list.name(p) == name) {
                return true;
            }
        }
        return false;
    };
    // At most 16 tracks: " 2" .. " 17" always finds one free.
    for (std::size_t n = 2;; ++n) {
        const std::string suffix = " " + std::to_string(n);
        std::string base = original.substr(0, tracks::name_max - std::min(tracks::name_max, suffix.size()));
        while (!base.empty() && base.back() == ' ') {
            base.pop_back();
        }
        std::string name = base + suffix;
        if (!taken(name) || n > max_tracks + 1) {
            return name;
        }
    }
}

std::string duplicate_note(const std::string& name, std::size_t mod_dropped)
{
    constexpr std::string_view dot = " \xc2\xb7 "; // " · "
    std::string s = name + " DUPLICATED" + std::string(dot) + "MUTED";
    if (mod_dropped > 0) {
        s += std::string(dot) + std::to_string(mod_dropped) + (mod_dropped == 1 ? " MODULATION" : " MODULATIONS") +
             " NOT COPIED";
    }
    return s;
}

std::string tracks_in_use_note(const TrackList& list)
{
    return std::to_string(list.capacity()) + " TRACKS IN USE";
}

std::string duplicate_refusal(engine::Engine::DuplicateError error)
{
    using E = engine::Engine::DuplicateError;
    switch (error) {
    case E::none: return {};
    case E::out_of_range: return "CAN'T DUPLICATE: NO SUCH TRACK";
    case E::same_track: return "CAN'T DUPLICATE A TRACK ONTO ITSELF";
    case E::dst_recording: return "CAN'T DUPLICATE WHILE RECORDING";
    case E::queue_full: return "DUPLICATE INCOMPLETE: ENGINE BUSY";
    }
    return {};
}

// ---------------------------------------------------------------------------
// Layout

TracksRowLayout layout_tracks_row(int width) noexcept
{
    using namespace tracks;
    TracksRowLayout l;
    l.width = width;
    const int available = width - fixed_w - gap;
    l.visible = std::max(1, (available + gap) / pitch);
    const int cells_w = l.visible * pitch - gap;
    l.cells = {0, 0, cells_w, cell_h};
    l.position_bar = {0, cell_h, cells_w, bar_h};
    const int fixed_x = std::max(cells_w + gap, width - fixed_w);
    // ADR 0332: MUTE MODE's and SOLO MODE's tiles are gone; + ADD takes
    // the whole column.
    l.add = {fixed_x, 0, fixed_w, cell_h};
    return l;
}

Rect cell_rect(const TracksRowLayout& layout, int slot) noexcept
{
    return {layout.cells.x + slot * tracks::pitch, layout.cells.y, tracks::cell_w, tracks::cell_h};
}

Rect cell_button_rect() noexcept
{
    using namespace tracks;
    return {cell_w - button_w, 0, button_w, button_h};
}

Rect cell_button_box() noexcept
{
    // Under the stripe (and 3 px clear of it), 7 px from the cell's right
    // edge as the text is from its left.
    using namespace tracks;
    const Rect r = cell_button_rect();
    constexpr int top = stripe_h + 3;
    return {r.x + 2, top, r.w - 2 - 7, r.bottom() - top};
}

// ---------------------------------------------------------------------------
// Scrolling

namespace {

std::size_t max_offset(std::size_t count, int visible) noexcept
{
    const auto v = static_cast<std::size_t>(std::max(1, visible));
    return count > v ? count - v : 0;
}

} // namespace

void RowScroll::clamp(std::size_t count, int visible) noexcept
{
    offset_ = std::min(offset_, max_offset(count, visible));
}

bool RowScroll::scroll(int cells, std::size_t count, int visible) noexcept
{
    const auto before = offset_;
    const auto target = static_cast<long long>(offset_) + cells;
    offset_ = static_cast<std::size_t>(std::max(0LL, target));
    clamp(count, visible);
    return offset_ != before;
}

bool RowScroll::bring_into_view(std::size_t position, std::size_t count, int visible) noexcept
{
    const auto before = offset_;
    const auto v = static_cast<std::size_t>(std::max(1, visible));
    if (position < offset_) {
        offset_ = position;
    } else if (position >= offset_ + v) {
        offset_ = position - v + 1;
    }
    clamp(count, visible);
    return offset_ != before;
}

void RowScroll::set_offset(std::size_t offset, std::size_t count, int visible) noexcept
{
    offset_ = offset;
    clamp(count, visible);
}

bool RowScroll::on_screen(std::size_t position, int visible) const noexcept
{
    return position >= offset_ && position < offset_ + static_cast<std::size_t>(std::max(1, visible));
}

PinSide RowScroll::pin(std::size_t selected, std::size_t count, int visible) const noexcept
{
    if (selected >= count || on_screen(selected, visible)) {
        return PinSide::none;
    }
    return selected < offset_ ? PinSide::left : PinSide::right;
}

std::vector<BarSegment> position_bar(const TracksRowLayout& layout, std::size_t count, const RowScroll& scroll,
                                     std::size_t selected)
{
    std::vector<BarSegment> out;
    if (count == 0) {
        return out;
    }
    constexpr int seg_gap = 2;
    const auto& bar = layout.position_bar;
    const long long span = bar.w + seg_gap;
    const auto n = static_cast<long long>(count);
    const bool scrolls = count > static_cast<std::size_t>(std::max(1, layout.visible));
    for (std::size_t i = 0; i < count; ++i) {
        const auto k = static_cast<long long>(i);
        const int x0 = bar.x + static_cast<int>(k * span / n);
        const int x1 = bar.x + static_cast<int>((k + 1) * span / n) - seg_gap;
        BarSegment s;
        s.position = i;
        s.selected = i == selected;
        s.on_screen = !scrolls || scroll.on_screen(i, layout.visible);
        const int h = s.selected ? bar.h : bar.h / 2;
        s.r = {x0, bar.bottom() - h, std::max(1, x1 - x0), h};
        out.push_back(s);
    }
    return out;
}

std::optional<std::size_t> position_at(const TracksRowLayout& layout, std::size_t count, int x) noexcept
{
    const auto& bar = layout.position_bar;
    if (count == 0 || x < bar.x || x >= bar.right()) {
        return std::nullopt;
    }
    const long long span = bar.w + 2;
    const auto i = static_cast<std::size_t>(static_cast<long long>(x - bar.x) * static_cast<long long>(count) / span);
    return std::min(i, count - 1);
}

// ---------------------------------------------------------------------------
// Cells

int meter_segments_lit(float peak) noexcept
{
    if (!(peak > 0.0f)) {
        return 0;
    }
    const float db = 20.0f * std::log10(peak);
    static constexpr std::array<float, 7> steps{-48.0f, -36.0f, -24.0f, -18.0f, -12.0f, -6.0f, -3.0f};
    int lit = 0;
    for (const float s : steps) {
        lit += db >= s ? 1 : 0;
    }
    if (db > 0.0f) {
        lit = tracks::meter_segments; // the red one: over 0 dB
    }
    return lit;
}

std::string source_text(const engine::TrackSource& source)
{
    switch (source.kind) {
    case engine::SourceKind::none: return {};
    case engine::SourceKind::master: return "MST";
    case engine::SourceKind::input:
        if (source.channels == 2) {
            return "IN " + std::to_string(source.first_channel + 1) + "-" + std::to_string(source.first_channel + 2);
        }
        return "IN " + std::to_string(source.first_channel + 1);
    }
    return {};
}

bool source_lost(const engine::TrackSource& source, int input_channels) noexcept
{
    if (source.kind != engine::SourceKind::input || input_channels < 0) {
        return false;
    }
    return static_cast<long long>(source.first_channel) + source.channels > input_channels;
}

std::string clip_text(std::uint32_t clip)
{
    std::string n = std::to_string(clip);
    while (n.size() < 3) {
        n.insert(n.begin(), '0');
    }
    return "CLIP_" + n;
}

CellLook cell_look(const TrackView& t, const CellContext& c)
{
    CellLook l;
    l.selected = c.selected;
    l.muted = t.mute;
    l.soloed = t.solo;
    l.button = mute_solo_of(t.mute, t.solo);
    l.solo_dim = solo_silenced(t, c.any_solo);
    l.source_tag = source_text(t.source);
    l.source_lost = source_lost(t.source, c.input_channels);
    l.frame = t.has_sound ? CellFrame::solid : CellFrame::dashed;
    if (l.source_lost) {
        l.frame = CellFrame::dotted;
        l.frame_px = 2;
    }

    // The meter: the track's output, or its source while it has no sound yet.
    l.meter_source = !t.has_sound;
    const float peak = l.meter_source ? std::max(t.source_peak[0], t.source_peak[1])
                                      : std::max(t.out_peak[0], t.out_peak[1]);
    l.meter_lit = meter_segments_lit(peak);
    l.meter_over = l.meter_lit == tracks::meter_segments;
    l.meter_hollow = t.mute;

    const int bpb = 4;
    const auto squares = [&](std::uint32_t left) {
        l.beats = std::max<int>(bpb, static_cast<int>(std::min<std::uint32_t>(left, 16)));
        l.beats_lit = static_cast<int>(std::min<std::uint32_t>(left, 16));
    };

    if (t.recording) {
        // Double 4 px frame and ● REC, steady (0052: red stays alarm-only).
        l.frame = CellFrame::doubled;
        l.frame_px = 4;
        l.glyph = CellGlyph::rec;
        l.state = t.clip_playing && t.steps > 0
                      ? "REC " + two_digits(t.step + 1u) + "/" + two_digits(t.steps)
                      : std::string("REC");
        if (t.clip_playing && t.steps > 0) {
            l.state_next = "REC " + two_digits((t.step + 1u) % t.steps + 1u) + "/" + two_digits(t.steps);
        }
    } else if (t.rec_armed) {
        l.frame = CellFrame::doubled;
        l.frame_px = 4;
        l.glyph = CellGlyph::rec;
        l.state = t.rec_stopping ? "STOP" : "ARMED";
        squares(t.rec_beats_left);
    } else if (t.take_recording) {
        // SOUND IN's REC take (issue #98): the double frame, steady, no ● (not a clip).
        l.frame = CellFrame::doubled;
        l.frame_px = 4;
        l.state = "TAKE REC";
    } else if (t.take_armed) {
        // STOP ARMED (0021): the frame jumps to 4 px and the stripe shows in
        // the first half of each beat; ARMED and the squares stay steady.
        l.frame_px = c.blink_on ? 4 : 1;
        l.stripe = c.blink_on;
        l.state = "ARMED";
        squares(t.take_beats_left);
    } else if (t.take_lost) {
        l.frame = CellFrame::error;
        l.frame_px = 2;
        l.state = "!! TAKE LOST";
        l.state_alarm = true;
    } else if (l.source_lost && !t.has_sound) {
        l.state = "NO SIGNAL";
        l.state_lavender = true;
        l.meter = false;
        l.hint = "- - - - - -";
    } else if (t.launch_pending && t.stop_pending) {
        l.glyph = CellGlyph::stop;
        l.state = "STOP WAIT";
    } else if (t.launch_pending) {
        l.glyph = CellGlyph::wait;
        l.state = clip_text(t.pending_clip);
    } else if (t.clip_playing) {
        l.glyph = CellGlyph::play;
        l.state = clip_text(t.clip);
        if (t.steps > 0) {
            l.state_next = l.state + " " + two_digits((t.step + 1u) % t.steps + 1u) + "/" + two_digits(t.steps);
            l.state += " " + two_digits(t.step + 1u) + "/" + two_digits(t.steps);
        }
    } else if (t.mute) {
        l.state = "MUTED";
    } else if (t.key_analyzing) {
        l.state = "ANALYZING";
    } else if (t.has_sound && t.osc_wave != engine::OscWave::none) {
        // Issue #169: an oscillator has no root; the cell names its wave.
        l.state = "IDLE " + std::string(osc_wave_name(t.osc_wave));
    } else if (t.has_sound && t.speech) {
        l.state = "IDLE SPEECH"; // issue #353
    } else if (t.has_sound && t.keymap) {
        l.state = "IDLE KEYMAP"; // issue #199: a root per zone
    } else if (t.has_sound) {
        // An unknown root: C3 plays the original pitch (ADR 0150).
        l.state = "IDLE " + note_name(t.root_origin == engine::RootOrigin::unknown ? 60 : t.root_note);
    } else if (t.source.live()) {
        l.state = "LISTENING";
    } else {
        l.state = "NO SOURCE";
        l.meter = false;
        l.hint = "TAP: SET SOURCE";
    }
    if (!l.meter) {
        l.meter_lit = 0;
        l.meter_over = false;
    }
    if (l.solo_dim) {
        l.meter_over = false; // dimmed, never red (ADR 0203)
    }
    return l;
}

bool solo_silenced(const TrackView& t, bool any_solo) noexcept
{
    return any_solo && !t.solo && !t.mute;
}

std::vector<engine::TrackSource> source_choices(int input_channels)
{
    const auto n = static_cast<std::uint32_t>(std::max(2, input_channels));
    std::vector<engine::TrackSource> out;
    out.push_back(engine::TrackSource::none());
    for (std::uint32_t first = 0; first < n; first += 2) {
        out.push_back(engine::TrackSource::mono(first));
        if (first + 1 < n) {
            out.push_back(engine::TrackSource::mono(first + 1));
            out.push_back(engine::TrackSource::stereo(first));
        }
    }
    out.push_back(engine::TrackSource::master());
    return out;
}

engine::TrackSource next_source(const engine::TrackSource& current, int input_channels)
{
    const auto choices = source_choices(input_channels);
    const auto it = std::find(choices.begin(), choices.end(), current);
    if (it == choices.end()) {
        return choices.front();
    }
    const auto next = it + 1;
    return next == choices.end() ? choices.front() : *next;
}

// ---------------------------------------------------------------------------
// HoldLatch (SCENES' PUT)

void HoldLatch::key_down(double now_ms) noexcept
{
    held_ = true;
    if (latched_) {
        was_latched_ = true; // a press while latched unlatches on its release
        return;
    }
    was_latched_ = false;
    if (now_ms - last_down_ms_ <= double_tap_ms) {
        latched_ = true; // a double tap latches; its release keeps it
        last_down_ms_ = -1.0e9;
        return;
    }
    last_down_ms_ = now_ms;
}

void HoldLatch::key_up(double) noexcept
{
    held_ = false;
    if (was_latched_) {
        latched_ = false; // a press while latched unlatches
        was_latched_ = false;
    }
}

void HoldLatch::toggle_latch() noexcept
{
    latched_ = !latched_;
    was_latched_ = false;
}

void HoldLatch::exit() noexcept
{
    latched_ = false;
    held_ = false;
    was_latched_ = false;
}

// ---------------------------------------------------------------------------
// Row actions

std::string row_action_name(const RowAction& a)
{
    switch (a.kind) {
    case RowActionKind::select: return "track_select_" + std::to_string(a.n);
    case RowActionKind::mute: return "track_mute_" + std::to_string(a.n);
    case RowActionKind::solo: return "track_solo_" + std::to_string(a.n);
    case RowActionKind::mute_solo: return "track_mute_solo_" + std::to_string(a.n);
    case RowActionKind::slot: return "track_slot_" + std::to_string(a.n);
    case RowActionKind::prev: return "track_prev";
    case RowActionKind::next: return "track_next";
    case RowActionKind::scroll_left: return "track_scroll_left";
    case RowActionKind::scroll_right: return "track_scroll_right";
    case RowActionKind::add: return "track_add";
    case RowActionKind::mute_selected: return "track_mute_selected";
    case RowActionKind::edit: return "track_edit";
    case RowActionKind::duplicate: return "track_duplicate";
    }
    return {};
}

std::optional<RowAction> parse_row_action(std::string_view name)
{
    constexpr std::string_view prefix = "track_";
    if (!name.starts_with(prefix)) {
        return std::nullopt;
    }
    name.remove_prefix(prefix.size());
    struct Plain {
        std::string_view name;
        RowActionKind kind;
    };
    static constexpr std::array<Plain, 8> plain{{{"prev", RowActionKind::prev},
                                                 {"next", RowActionKind::next},
                                                 {"scroll_left", RowActionKind::scroll_left},
                                                 {"scroll_right", RowActionKind::scroll_right},
                                                 {"add", RowActionKind::add},
                                                 {"mute_selected", RowActionKind::mute_selected},
                                                 {"edit", RowActionKind::edit},
                                                 {"duplicate", RowActionKind::duplicate}}};
    for (const auto& p : plain) {
        if (name == p.name) {
            return RowAction{p.kind, 0};
        }
    }
    struct Numbered {
        std::string_view prefix;
        RowActionKind kind;
        int max;
    };
    // mute_solo_ before mute_, which it starts with.
    static constexpr std::array<Numbered, 5> numbered{{{"select_", RowActionKind::select, static_cast<int>(max_tracks)},
                                                       {"mute_solo_", RowActionKind::mute_solo, static_cast<int>(max_tracks)},
                                                       {"mute_", RowActionKind::mute, static_cast<int>(max_tracks)},
                                                       {"solo_", RowActionKind::solo, static_cast<int>(max_tracks)},
                                                       {"slot_", RowActionKind::slot, static_cast<int>(tracks::slot_keys)}}};
    for (const auto& p : numbered) {
        if (!name.starts_with(p.prefix)) {
            continue;
        }
        const auto digits = name.substr(p.prefix.size());
        int n = 0;
        const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), n);
        if (ec != std::errc{} || end != digits.data() + digits.size() || n < 1 || n > p.max) {
            return std::nullopt;
        }
        return RowAction{p.kind, n};
    }
    return std::nullopt;
}

std::size_t drop_mode_actions(engine::Mapping& mapping)
{
    const auto before = mapping.bindings.size();
    std::erase_if(mapping.bindings, [](const engine::Binding& b) {
        return b.action.type == engine::ActionType::app &&
               (b.action.app == "track_mute_mode" || b.action.app == "track_solo_mode");
    });
    return before - mapping.bindings.size();
}

// ---------------------------------------------------------------------------
// Names

void NameTyping::begin(std::string current)
{
    active_ = true;
    text_ = std::move(current);
    if (text_.size() > tracks::name_max) {
        text_.resize(tracks::name_max);
    }
}

bool NameTyping::key(char c)
{
    if (!active_ || text_.size() >= tracks::name_max) {
        return false;
    }
    if (c >= 'a' && c <= 'z') {
        c = static_cast<char>(c - 'a' + 'A');
    }
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '_' || c == '-' ||
                    c == '.' || c == '#';
    if (!ok || (c == ' ' && text_.empty())) {
        return false;
    }
    text_.push_back(c);
    return true;
}

void NameTyping::backspace() noexcept
{
    if (active_ && !text_.empty()) {
        text_.pop_back();
    }
}

std::string NameTyping::commit()
{
    active_ = false;
    std::string s = std::move(text_);
    text_.clear();
    while (!s.empty() && s.back() == ' ') {
        s.pop_back();
    }
    return s;
}

void NameTyping::cancel() noexcept
{
    active_ = false;
    text_.clear();
}

// ---------------------------------------------------------------------------
// The edit strip

EditStripLayout layout_edit_strip(int width, int height) noexcept
{
    constexpr int g = 8;
    constexpr int h = 44;
    EditStripLayout l;
    const int cell_top = std::max(0, (height - tracks::bar_h - tracks::cell_h) / 2);
    const int top = cell_top + tracks::cell_h - h - 4; // controls sit just inside the strip's frame
    l.label_y = top - 18;
    l.done = {0, cell_top, 72, tracks::cell_h};

    // The 8 swatches and a wider Name where they fit, else a cycling tile.
    constexpr int name_w = 180;
    constexpr int name_wide = 220;
    constexpr int colour_w = 64;
    constexpr int swatch_w = 44;
    constexpr int swatch_gap = 2;
    constexpr int swatches_w = static_cast<int>(tracks::colours) * swatch_w + (static_cast<int>(tracks::colours) - 1) * swatch_gap;
    constexpr int dup_w = 72; // DUPLICATE (issue #233)
    // ADR 0332: one MUTE/SOLO (80) where MUTE and SOLO were (56 each); the
    // rest of their room widens Source.
    constexpr int source_w = 136;
    constexpr int mute_solo_w = 80;
    constexpr int rest = source_w + g + 64 + g + mute_solo_w + g + 48 + 4 + 48 + g + dup_w + g + 2 * 44;
    const int full = 72 + g + name_wide + g + swatches_w + g + rest;
    l.swatches = width >= full;

    int x = l.done.right() + g;
    const auto take = [&](Rect& r, int w) {
        r = {x, top, w, h};
        x += w + g;
    };
    take(l.name, l.swatches ? name_wide : name_w);
    if (l.swatches) {
        l.colour = {x, top, swatches_w, h};
        for (std::size_t i = 0; i < tracks::colours; ++i) {
            l.swatch[i] = {x + static_cast<int>(i) * (swatch_w + swatch_gap), top, swatch_w, h};
        }
        x += swatches_w + g;
    } else {
        take(l.colour, colour_w);
    }
    take(l.source, source_w);
    take(l.monitor, 64);
    take(l.mute_solo, mute_solo_w);
    l.move_left = {x, top, 48, h};
    l.move_right = {x + 52, top, 48, h};
    x += 100 + g;
    take(l.dup, dup_w);
    l.del = {x, top, 2 * 44, h};
    return l;
}

// ---------------------------------------------------------------------------
// Debug demo

const char* demo_track_name(std::size_t track) noexcept
{
    static constexpr std::array<const char*, demo_track_count> names{
        "TAKE_004", "BASS_LOOP", "VOX_CHOP", "AMEN_BREAK_170", "KICK_4", "HATS",  "PAD_IN",
        "GTR_DI",   "RESAMPLE",  "",         "CHOIR",          "SUB_808", "SNARE", "FX_RISER"};
    return track < names.size() ? names[track] : "";
}

void demo_track_states(ViewState& state, double now_ms)
{
    state.input_channels = 4;
    const double beat_ms = 60000.0 / 120.0;
    const auto beat = static_cast<std::uint32_t>(now_ms / beat_ms);
    const auto level = [&](std::size_t t, double base_db) {
        // A moving level: a slow swing plus a beat pulse, per track.
        const double swing = 6.0 * std::sin(now_ms / 700.0 + static_cast<double>(t));
        const double pulse = std::fmod(now_ms, beat_ms) < 120.0 ? 4.0 : 0.0;
        const auto v = static_cast<float>(std::pow(10.0, (base_db + swing + pulse) / 20.0));
        return std::array<float, 2>{v, v * 0.9f};
    };
    for (std::size_t t = 0; t < demo_track_count && t < max_tracks; ++t) {
        TrackView v;
        v.root_note = static_cast<std::uint8_t>(50 + t);
        v.has_sound = true;
        v.source = engine::TrackSource::stereo(0);
        switch (t) {
        case 0: // playing a clip
            v.clip_playing = true;
            v.clip = 12;
            v.steps = 16;
            v.step = static_cast<std::uint16_t>((now_ms / (beat_ms / 4.0))) % 16u;
            v.out_peak = level(t, -14.0);
            break;
        case 1: // playing, selected
            v.clip_playing = true;
            v.clip = 7;
            v.steps = 16;
            v.step = static_cast<std::uint16_t>((now_ms / (beat_ms / 4.0))) % 16u;
            v.out_peak = level(t, -8.0);
            break;
        case 2: // a sound, idle
            break;
        case 3: // recording a MIDI clip, hot
            v.recording = true;
            v.clip_playing = true;
            v.clip = 21;
            v.steps = 16;
            v.step = static_cast<std::uint16_t>((now_ms / (beat_ms / 4.0))) % 16u;
            v.out_peak = level(t, -2.0);
            break;
        case 4: // STOP armed, counting down, listening
            v.has_sound = false;
            v.take_armed = true;
            v.take_beats_left = 4u - beat % 4u;
            v.take_bars = 4;
            v.source_peak = level(t, -12.0);
            break;
        case 5: // muted, playing
            v.mute = true;
            v.clip_playing = true;
            v.clip = 3;
            v.steps = 8;
            v.step = static_cast<std::uint16_t>((now_ms / (beat_ms / 2.0))) % 8u;
            v.out_peak = level(t, -10.0);
            break;
        case 6: // listening on IN 3-4, no sound yet
            v.has_sound = false;
            v.source = engine::TrackSource::stereo(2);
            v.source_peak = level(t, -20.0);
            break;
        case 7: // its source is not on the device
            v.has_sound = false;
            v.source = engine::TrackSource::stereo(30); // IN 31-32: on no device here
            break;
        case 8: // a take that could not be copied
            v.has_sound = false;
            v.source = engine::TrackSource::master();
            v.take_lost = true;
            break;
        case 9: // empty
            v.has_sound = false;
            v.source = engine::TrackSource::none();
            break;
        case 10: // a launch pending
            v.launch_pending = true;
            v.pending_clip = 31;
            break;
        case 11: // analysing its key
            v.key_analyzing = true;
            v.source = engine::TrackSource::mono(0);
            break;
        case 12: // idle
            v.source = engine::TrackSource::mono(1);
            break;
        case 13: // a stop pending
            v.clip_playing = true;
            v.clip = 40;
            v.steps = 16;
            v.step = 3;
            v.launch_pending = true;
            v.stop_pending = true;
            v.out_peak = level(t, -18.0);
            break;
        default: break;
        }
        state.tracks[t] = v;
    }
}

void demo_solo_states(ViewState& state) noexcept
{
    state.tracks[0].solo = true; // playing
    state.tracks[3].solo = true; // recording, hot (its red over segment stays: it is heard)
}

} // namespace pun::ui
