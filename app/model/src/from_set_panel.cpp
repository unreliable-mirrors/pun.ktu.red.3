// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/from_set_panel.hpp>

#include <pun/engine/sample.hpp>
#include <pun/ui/tracks_row.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace pun::ui {

namespace {

const FromSetTrack* row_of(const FromSetOutline& o, const FromSetPick& p) noexcept
{
    return p.item != FromSetItem::none && p.row < o.tracks.size() ? &o.tracks[p.row] : nullptr;
}

std::string tnum(const FromSetTrack& t)
{
    return "T" + track_number(t.number > 0 ? t.number - 1 : 0);
}

bool sound_there(const FromSetTrack& t, std::size_t slot) noexcept
{
    return t.sounds[slot].kind != FromSetSoundKind::none;
}

} // namespace

// ---------------------------------------------------------------------------
// What is picked

std::optional<FromSetKey> from_set_lit_key(const FromSetPick& pick) noexcept
{
    switch (pick.item) {
    case FromSetItem::none: return std::nullopt;
    case FromSetItem::track: return FromSetKey::track;
    case FromSetItem::sound_a:
    case FromSetItem::sound_b: return FromSetKey::sound;
    case FromSetItem::track_fx: return FromSetKey::track_fx;
    case FromSetItem::midi_fx: return FromSetKey::midi_fx;
    case FromSetItem::clip: return FromSetKey::clip;
    }
    return std::nullopt;
}

bool from_set_pick_plays(const FromSetOutline& outline, const FromSetPick& pick) noexcept
{
    const auto* t = row_of(outline, pick);
    if (t == nullptr) {
        return false;
    }
    switch (pick.item) {
    case FromSetItem::sound_a: return sound_there(*t, 0);
    case FromSetItem::sound_b: return sound_there(*t, 1);
    case FromSetItem::clip: return pick.clip < t->clips.size();
    default: return false;
    }
}

FromSetPick from_set_valid_pick(const FromSetOutline& outline, const FromSetPick& pick) noexcept
{
    const auto* t = row_of(outline, pick);
    if (t == nullptr || (pick.item == FromSetItem::clip && pick.clip >= t->clips.size())) {
        return {};
    }
    return pick;
}

std::optional<FromSetRequest> from_set_request(FromSetKey key, const FromSetOutline& outline, const FromSetPick& pick,
                                               const FromSetInto& into)
{
    const auto* t = row_of(outline, pick);
    if (t == nullptr) {
        return std::nullopt;
    }
    FromSetRequest r;
    r.source_track = t->track;
    switch (key) {
    case FromSetKey::track:
        if (!(into.on_row && into.empty) && !into.free) {
            return std::nullopt; // nowhere to go
        }
        r.part = FromSetPart::track;
        return r;
    case FromSetKey::track_over:
        if (!into.on_row || into.empty) {
            return std::nullopt; // TRACK goes there already
        }
        r.part = FromSetPart::track;
        r.into = into.selected;
        r.confirm = true;
        return r;
    case FromSetKey::sound:
        if (!into.on_row || (!sound_there(*t, 0) && !sound_there(*t, 1))) {
            return std::nullopt;
        }
        r.part = FromSetPart::sound;
        return r;
    case FromSetKey::track_fx:
        if (!into.on_row || t->track_fx.empty()) {
            return std::nullopt;
        }
        r.part = FromSetPart::track_fx;
        return r;
    case FromSetKey::midi_fx:
        if (!into.on_row || t->midi_fx.empty()) {
            return std::nullopt;
        }
        r.part = FromSetPart::midi_fx;
        return r;
    case FromSetKey::clip:
        if (!into.on_row || pick.item != FromSetItem::clip || pick.clip >= t->clips.size()) {
            return std::nullopt;
        }
        r.part = FromSetPart::clip;
        r.clip = t->clips[pick.clip].id;
        return r;
    case FromSetKey::all_clips:
        if (!into.on_row || t->clips.empty()) {
            return std::nullopt;
        }
        r.part = FromSetPart::clips;
        return r;
    case FromSetKey::undo:
    case FromSetKey::count: break;
    }
    return std::nullopt;
}

FromSetKeyLook from_set_key_look(FromSetKey key, const FromSetOutline& outline, const FromSetPick& pick,
                                 const FromSetInto& into, bool can_undo)
{
    FromSetKeyLook l;
    const std::string to = "> " + into.selected_number;
    switch (key) {
    case FromSetKey::track:
        l.text = "COPY TRACK";
        if (into.on_row && into.empty) {
            l.detail = to;
        } else if (into.free) {
            l.detail = "> NEW " + into.free_number;
        } else {
            l.detail = "ALL IN USE";
        }
        break;
    case FromSetKey::track_over:
        l.text = "TRACK";
        l.detail = "OVER " + into.selected_number;
        break;
    case FromSetKey::sound: l.text = "SOUND"; l.detail = to; break;
    case FromSetKey::track_fx: l.text = "TRACK FX"; l.detail = to; break;
    case FromSetKey::midi_fx: l.text = "MIDI FX"; l.detail = to; break;
    case FromSetKey::clip: l.text = "CLIP"; l.detail = to; break;
    case FromSetKey::all_clips: l.text = "ALL CLIPS"; l.detail = to; break;
    case FromSetKey::undo: l.text = "UNDO"; break;
    case FromSetKey::count: break;
    }
    if (key == FromSetKey::undo) {
        l.enabled = can_undo;
    } else {
        l.enabled = from_set_request(key, outline, pick, into).has_value();
        l.lit = l.enabled && from_set_lit_key(pick) == key;
    }
    return l;
}

std::string from_set_bars_text(std::uint32_t bars)
{
    return std::to_string(bars) + (bars == 1 ? " BAR" : " BARS");
}

std::string from_set_pick_text(const FromSetOutline& outline, const FromSetPick& pick)
{
    const auto* t = row_of(outline, pick);
    if (t == nullptr) {
        return {};
    }
    std::string s = tnum(*t) + " " + t->name;
    switch (pick.item) {
    case FromSetItem::sound_a: s += " · SOUND A"; break;
    case FromSetItem::sound_b: s += " · SOUND B"; break;
    case FromSetItem::track_fx: s += " · TRACK FX"; break;
    case FromSetItem::midi_fx: s += " · MIDI FX"; break;
    case FromSetItem::clip:
        if (pick.clip < t->clips.size()) {
            const auto& c = t->clips[pick.clip];
            s += " · " + c.name + " " + from_set_bars_text(c.bars);
        }
        break;
    default: break;
    }
    return s;
}

std::string from_set_picked_note(const FromSetOutline& outline, const FromSetPick& pick)
{
    const auto what = from_set_pick_text(outline, pick);
    return what.empty() ? std::string("TAP A TRACK, A SOUND, A CHAIN OR A CLIP TO PICK IT")
                        : "PICKED " + what + ". THE LIT KEY COPIES IT";
}

std::string from_set_confirm_note(const FromSetOutline& outline, const FromSetPick& pick, const FromSetInto& into)
{
    const auto* t = row_of(outline, pick);
    if (t == nullptr) {
        return {};
    }
    return "REPLACE T" + into.selected_number + " " + into.selected_name + " WITH " + tnum(*t) + " " + t->name +
           "? ✓ TO REPLACE, UNDO BRINGS IT BACK";
}

std::string from_set_summary(const FromSetOutline& outline)
{
    std::size_t clips = 0;
    for (const auto& t : outline.tracks) {
        clips += t.clips.size();
    }
    const auto n = outline.tracks.size();
    const auto bpm = static_cast<long>(std::lround(outline.tempo_bpm));
    return std::to_string(n) + (n == 1 ? " TRACK · " : " TRACKS · ") + std::to_string(clips) +
           (clips == 1 ? " CLIP · " : " CLIPS · ") + std::to_string(bpm) + " BPM " +
           std::to_string(outline.beats_per_bar) + "/4";
}

std::string_view from_set_kind_text(FromSetSoundKind kind) noexcept
{
    switch (kind) {
    case FromSetSoundKind::none: return "";
    case FromSetSoundKind::sample: return "SAMPLE";
    case FromSetSoundKind::osc: return "OSC";
    case FromSetSoundKind::keymap: return "KEYMAP";
    case FromSetSoundKind::speech: return "SPEECH";
    }
    return "";
}

std::string from_set_chain_count(std::size_t effects)
{
    return std::to_string(effects) + (effects == 1 ? " EFFECT" : " EFFECTS");
}

std::string from_set_chain_names(const std::vector<std::string>& effects)
{
    std::string s;
    for (const auto& e : effects) {
        if (!s.empty()) {
            s += " · ";
        }
        s += e;
    }
    return s;
}

// ---------------------------------------------------------------------------
// Layout

FromSetPanelLayout layout_from_set_panel(int width, int height) noexcept
{
    using namespace from_set_panel;
    FromSetPanelLayout l;
    l.width = width;
    l.height = height;
    const int inner = std::max(0, width - 2 * pad);
    const int right = pad + inner;

    // The header: FROM SET, the name and status, the buttons at the right.
    l.title = {pad, pad, title_w, header_h};
    l.close = {right - close_w, pad, close_w, header_h};
    l.other_set = {l.close.x - gap - other_w, pad, other_w, header_h};
    l.stop = {l.other_set.x - gap - stop_w, pad, stop_w, header_h};
    l.file = {l.close.x - gap - file_w, pad, file_w, header_h};
    const int name_x = l.title.right() + gap;
    l.name = {name_x, pad, std::max(0, l.stop.x - gap - name_x), header_h};

    // The keys at the bottom, the line over them.
    const int keys_y = std::max(0, height - pad - key_h);
    const int note_y = std::max(0, keys_y - 2 - head_h);
    l.down = {right - arrow_w, keys_y, arrow_w, key_h};
    l.up = {l.down.x - gap - arrow_w, keys_y, arrow_w, key_h};
    const int into_w = std::clamp(inner * 16 / 100, 120, 240);
    l.into = {pad, keys_y, into_w, key_h};
    l.into_label = {pad, note_y, into_w, head_h};
    l.range = {l.up.x - 40, note_y, l.down.right() - (l.up.x - 40), head_h};
    // The copy keys between INTO and ▲: as wide as they'd like, narrower
    // when that doesn't fit (TRACK OVER keeps room for ✕ and ✓).
    {
        constexpr std::array<int, from_set_key_count> wide{156, 112, 112, 124, 112, 104, 120, 92};
        constexpr std::array<int, from_set_key_count> compact{104, 96, 72, 80, 80, 64, 80, 64};
        const int x0 = l.into.right() + gap;
        const int avail = std::max(0, l.up.x - gap - x0 - static_cast<int>(from_set_key_count - 1) * gap);
        int sum_wide = 0;
        int sum_compact = 0;
        for (std::size_t i = 0; i < from_set_key_count; ++i) {
            sum_wide += wide[i];
            sum_compact += compact[i];
        }
        std::array<int, from_set_key_count> w{};
        for (std::size_t i = 0; i < from_set_key_count; ++i) {
            if (avail >= sum_wide) {
                w[i] = wide[i];
            } else if (avail >= sum_compact) {
                // Between the two: the extra room shared as the wide widths are.
                w[i] = compact[i] + (wide[i] - compact[i]) * (avail - sum_compact) / std::max(1, sum_wide - sum_compact);
            } else {
                w[i] = std::max(key_h, compact[i] * avail / std::max(1, sum_compact));
            }
        }
        int x = x0;
        for (std::size_t i = 0; i < from_set_key_count; ++i) {
            l.keys[i] = {x, keys_y, w[i], key_h};
            x += w[i] + gap;
        }
        const auto& over = l.keys[static_cast<std::size_t>(FromSetKey::track_over)];
        const int half = (over.w - gap) / 2;
        l.confirm_no = {over.x, keys_y, half, key_h};
        l.confirm_yes = {over.right() - half, keys_y, half, key_h};
        const int note_x = l.keys[0].x;
        l.note = {note_x, note_y, std::max(0, l.range.x - gap - note_x), head_h};
    }

    // The grid: the column heads, then the rows down to the line.
    const int heads_y = pad + header_h + 8;
    {
        constexpr std::array<int, from_set_column_count - 1> per_mille{105, 135, 135, 140, 90};
        int x = pad;
        for (std::size_t c = 0; c + 1 < from_set_column_count; ++c) {
            const int w = inner * per_mille[c] / 1000;
            l.heads[c] = {x, heads_y, w, head_h};
            x += w + gap;
        }
        l.heads[from_set_column_count - 1] = {x, heads_y, std::max(0, right - x), head_h};
    }
    l.rows_y = heads_y + head_h + 2;
    l.row_h = height >= tall_from ? row_tall : row_short;
    const int rows_h = std::max(0, note_y - 6 - l.rows_y);
    l.rows_shown = static_cast<std::size_t>(std::max(0, (rows_h + gap) / (l.row_h + gap)));
    {
        const int cw = l.heads[from_set_column_count - 1].w;
        l.clips_fit = static_cast<std::size_t>(std::max(0, (cw + gap) / (clip_w + gap)));
        l.clips_fit_more = static_cast<std::size_t>(std::max(0, (cw - l.row_h) / (clip_w + gap))); // "+N": square
    }

    // Picking a set: the list under its head, down to the line.
    l.list_head = {pad, heads_y, inner, head_h};
    l.list_shown = l.rows_shown;
    return l;
}

Rect from_set_cell(const FromSetPanelLayout& l, std::size_t shown, FromSetColumn column) noexcept
{
    if (shown >= l.rows_shown || column == FromSetColumn::count) {
        return {};
    }
    const auto& h = l.heads[static_cast<std::size_t>(column)];
    return {h.x, l.rows_y + static_cast<int>(shown) * (l.row_h + from_set_panel::gap), h.w, l.row_h};
}

Rect from_set_list_row(const FromSetPanelLayout& l, std::size_t shown) noexcept
{
    if (shown >= l.list_shown) {
        return {};
    }
    return {l.list_head.x, l.rows_y + static_cast<int>(shown) * (l.row_h + from_set_panel::gap), l.list_head.w,
            l.row_h};
}

FromSetClipTiles from_set_clip_tiles(const FromSetPanelLayout& l, std::size_t shown, std::size_t clips,
                                     std::size_t offset)
{
    using namespace from_set_panel;
    FromSetClipTiles t;
    const auto area = from_set_cell(l, shown, FromSetColumn::clips);
    if (area.empty() || clips == 0) {
        return t;
    }
    const bool all_fit = clips <= l.clips_fit;
    t.first = all_fit ? 0 : std::min(offset, clips - 1);
    const std::size_t room = all_fit ? clips : l.clips_fit_more;
    t.count = std::min(room, clips - t.first);
    t.hidden = clips - t.count;
    for (std::size_t i = 0; i < t.count; ++i) {
        t.tiles.push_back({area.x + static_cast<int>(i) * (clip_w + gap), area.y, clip_w, area.h});
    }
    if (t.hidden > 0) {
        const int x = area.x + static_cast<int>(t.count) * (clip_w + gap);
        t.more = {x, area.y, area.h, area.h}; // square
    }
    return t;
}

std::size_t from_set_next_clip_offset(const FromSetPanelLayout& l, std::size_t clips, std::size_t offset) noexcept
{
    if (clips <= l.clips_fit || l.clips_fit_more == 0) {
        return 0;
    }
    const std::size_t next = offset + l.clips_fit_more;
    return next >= clips ? 0 : next;
}

std::size_t from_set_offset_showing(const FromSetPanelLayout& l, std::size_t clips, std::size_t offset,
                                    std::size_t clip) noexcept
{
    if (clips <= l.clips_fit || l.clips_fit_more == 0) {
        return 0;
    }
    if (clip >= offset && clip < offset + l.clips_fit_more) {
        return offset;
    }
    return clip - clip % l.clips_fit_more;
}

std::size_t from_set_first_showing(std::size_t first, std::size_t shown, std::size_t rows, std::size_t row) noexcept
{
    if (shown == 0 || rows <= shown) {
        return 0;
    }
    first = std::min(first, rows - shown);
    if (row < first) {
        return row;
    }
    if (row >= first + shown) {
        return row + 1 - shown;
    }
    return first;
}

std::string from_set_range_text(std::size_t first, std::size_t shown, std::size_t rows)
{
    if (rows == 0) {
        return {};
    }
    const std::size_t last = std::min(rows, first + shown);
    return std::to_string(first + 1) + "-" + std::to_string(last) + " OF " + std::to_string(rows);
}

// ---------------------------------------------------------------------------
// MIDI learn

namespace {

constexpr std::array<std::string_view, from_set_ctl_count> action_names{
    "fromset_open",         "fromset_stop",          "fromset_other_set",    "fromset_close",
    "fromset_file",         "fromset_copy_track",    "fromset_track_over",   "fromset_confirm",
    "fromset_cancel",       "fromset_copy_sound",    "fromset_copy_track_fx", "fromset_copy_midi_fx",
    "fromset_copy_clip",    "fromset_copy_all_clips", "fromset_undo",        "fromset_row_up",
    "fromset_row_down",     "fromset_pick_track",    "fromset_pick_sound_a", "fromset_pick_sound_b",
    "fromset_pick_track_fx", "fromset_pick_midi_fx", "fromset_pick_clip",
};

constexpr std::array<FromSetCtl, from_set_key_count> key_ctls{
    FromSetCtl::copy_track, FromSetCtl::track_over, FromSetCtl::copy_sound,     FromSetCtl::copy_track_fx,
    FromSetCtl::copy_midi_fx, FromSetCtl::copy_clip, FromSetCtl::copy_all_clips, FromSetCtl::undo,
};

bool inside(const Rect& r, int x, int y) noexcept
{
    return !r.empty() && x >= r.x && x < r.right() && y >= r.y && y < r.bottom();
}

} // namespace

std::string_view from_set_action_name(FromSetCtl ctl) noexcept
{
    const auto i = static_cast<std::size_t>(ctl);
    return i < action_names.size() ? action_names[i] : std::string_view{};
}

std::optional<FromSetCtl> parse_from_set_action(std::string_view name) noexcept
{
    for (std::size_t i = 0; i < action_names.size(); ++i) {
        if (action_names[i] == name) {
            return static_cast<FromSetCtl>(i);
        }
    }
    return std::nullopt;
}

std::optional<FromSetKey> from_set_ctl_key(FromSetCtl ctl) noexcept
{
    for (std::size_t i = 0; i < key_ctls.size(); ++i) {
        if (key_ctls[i] == ctl) {
            return static_cast<FromSetKey>(i);
        }
    }
    return std::nullopt;
}

FromSetCtl from_set_key_ctl(FromSetKey key) noexcept
{
    const auto i = static_cast<std::size_t>(key);
    return i < key_ctls.size() ? key_ctls[i] : FromSetCtl::count;
}

Rect from_set_ctl_rect(const FromSetPanelLayout& l, bool browsing, FromSetCtl ctl) noexcept
{
    if (const auto key = from_set_ctl_key(ctl)) {
        return browsing ? l.keys[static_cast<std::size_t>(*key)] : Rect{};
    }
    // The pick actions: the first row's cells stand for them.
    const auto cell = [&](FromSetColumn c) { return browsing ? from_set_cell(l, 0, c) : Rect{}; };
    switch (ctl) {
    case FromSetCtl::open: return l.title;
    case FromSetCtl::stop: return browsing ? l.stop : Rect{};
    case FromSetCtl::other_set: return browsing ? l.other_set : Rect{};
    case FromSetCtl::close: return l.close;
    case FromSetCtl::file: return browsing ? Rect{} : l.file;
    case FromSetCtl::confirm: return browsing ? l.confirm_yes : Rect{};
    case FromSetCtl::cancel: return browsing ? l.confirm_no : Rect{};
    case FromSetCtl::row_up: return browsing ? l.up : Rect{};
    case FromSetCtl::row_down: return browsing ? l.down : Rect{};
    case FromSetCtl::pick_track: return cell(FromSetColumn::track);
    case FromSetCtl::pick_sound_a: return cell(FromSetColumn::sound_a);
    case FromSetCtl::pick_sound_b: return cell(FromSetColumn::sound_b);
    case FromSetCtl::pick_track_fx: return cell(FromSetColumn::track_fx);
    case FromSetCtl::pick_midi_fx: return cell(FromSetColumn::midi_fx);
    case FromSetCtl::pick_clip: return cell(FromSetColumn::clips);
    default: return {};
    }
}

std::optional<FromSetCtl> from_set_ctl_at(const FromSetPanelLayout& l, bool browsing, int x, int y) noexcept
{
    // ✕ and ✓ are drawn in TRACK OVER's place while it asks: in learn mode
    // TRACK OVER's own action wins there.
    for (std::size_t i = 0; i < from_set_ctl_count; ++i) {
        const auto c = static_cast<FromSetCtl>(i);
        if (c == FromSetCtl::confirm || c == FromSetCtl::cancel) {
            continue;
        }
        if (inside(from_set_ctl_rect(l, browsing, c), x, y)) {
            return c;
        }
    }
    if (browsing) {
        // Any row's cell: that column's pick.
        for (std::size_t s = 1; s < l.rows_shown; ++s) {
            for (std::size_t col = 0; col < from_set_column_count; ++col) {
                if (inside(from_set_cell(l, s, static_cast<FromSetColumn>(col)), x, y)) {
                    return static_cast<FromSetCtl>(static_cast<std::size_t>(FromSetCtl::pick_track) + col);
                }
            }
        }
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// The demo

namespace {

std::shared_ptr<const engine::Sample> demo_sample(double hz, double seconds)
{
    constexpr double rate = 48000.0;
    const auto frames = static_cast<std::size_t>(seconds * rate);
    std::vector<float> v(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / rate;
        v[i] = static_cast<float>(0.5 * std::exp(-4.0 * t) * std::sin(2.0 * std::numbers::pi * hz * t));
    }
    return engine::Sample::make_mono(rate, v);
}

engine::ClipContents demo_clip(std::string name, std::uint32_t bars, std::uint8_t low, std::uint32_t steps,
                               std::uint32_t seed)
{
    engine::ClipContents c;
    c.name = std::move(name);
    c.beats = bars * 4;
    const engine::ClipTick len = c.length_ticks();
    const engine::ClipTick step = len / std::max<std::uint32_t>(1, steps);
    std::uint32_t r = seed;
    for (std::uint32_t i = 0; i < steps; ++i) {
        r = r * 1103515245u + 12345u;
        if ((r >> 16) % 4 == 0 && i % 2 == 1) {
            continue; // a rest
        }
        engine::ClipNote n;
        n.pitch = static_cast<std::uint8_t>(low + (r >> 20) % 12);
        n.start = step * i;
        n.length = std::max<engine::ClipTick>(1, step * (1 + (r >> 24) % 2) - 10);
        if (n.start + n.length > len) {
            n.length = len - n.start;
        }
        c.notes.push_back(n);
    }
    return c;
}

} // namespace

engine::SetState demo_from_set_state()
{
    using engine::EffectType;
    using engine::MidiFxType;
    engine::SetState s;
    s.transport.tempo_bpm = 124.0;
    constexpr std::size_t n = 7;
    s.tracks.resize(n);
    s.channels.resize(n);
    const auto fx = [&](std::size_t t, std::initializer_list<EffectType> types) {
        std::size_t i = 0;
        for (const auto type : types) {
            s.channels[t].fx.slots[i++].type = type;
        }
    };
    const auto midi = [&](std::size_t t, MidiFxType type) { s.channels[t].midi_fx.slots[0].type = type; };
    s.tracks[0].a.audio = demo_sample(55.0, 0.6); // KICK
    fx(0, {EffectType::distortion, EffectType::eq});
    s.tracks[1].a.audio = demo_sample(190.0, 0.4); // SNARE
    s.tracks[1].b.audio = demo_sample(240.0, 0.8);
    fx(1, {EffectType::reverb});
    s.tracks[2].a.audio = demo_sample(4000.0, 2.0); // HATS
    fx(2, {EffectType::autopan, EffectType::chop});
    midi(2, MidiFxType::offset);
    s.tracks[3].a.osc.wave = engine::OscWave::saw; // BASS
    s.tracks[3].b.osc.wave = engine::OscWave::square;
    fx(3, {EffectType::filter, EffectType::comp});
    midi(3, MidiFxType::glide);
    s.tracks[4].a.speech.on = true; // VOX
    s.tracks[4].a.speech.voice = "classic/silver";
    s.tracks[4].a.speech.text = "hold on";
    fx(4, {EffectType::delay, EffectType::reverb});
    midi(4, MidiFxType::chord);
    s.tracks[5].a.audio = demo_sample(300.0, 1.2); // PERC
    fx(5, {EffectType::lofi});
    midi(5, MidiFxType::arp);
    s.tracks[6].a.audio = demo_sample(800.0, 4.0); // RISER
    s.tracks[6].b.audio = demo_sample(120.0, 3.0);
    fx(6, {EffectType::delay, EffectType::reverb, EffectType::eq});

    struct C {
        std::size_t track;
        const char* name;
        std::uint32_t bars;
        std::uint8_t low;
        std::uint32_t steps;
    };
    const std::array<C, 18> clips{{
        {0, "VERSE", 4, 36, 16}, {0, "FILL", 1, 36, 8},   {0, "DROP", 8, 36, 32},  {1, "VERSE", 4, 38, 8},
        {1, "ROLL", 2, 38, 24},  {2, "16THS", 2, 42, 32}, {2, "OPEN", 4, 46, 16},  {3, "VERSE", 4, 33, 16},
        {3, "CHORUS", 8, 33, 32}, {3, "OUTRO", 2, 33, 8}, {4, "HOOK", 2, 60, 6},   {4, "VERSE", 4, 60, 8},
        {5, "GROOVE", 4, 48, 24}, {6, "BUILD", 8, 48, 32}, {6, "DROP FX", 1, 48, 8}, {6, "BREAK", 4, 48, 16},
        {6, "TAIL", 2, 48, 12},  {6, "LIFT", 1, 48, 6},
    }};
    std::array<std::size_t, n> place{};
    std::size_t scenes = 0;
    for (std::size_t i = 0; i < clips.size(); ++i) {
        const auto& c = clips[i];
        const auto id = static_cast<engine::ClipId>(i + 1);
        s.clips.push_back({id, demo_clip(c.name, c.bars, c.low, c.steps, static_cast<std::uint32_t>(i * 7 + 3)), false});
        const std::size_t scene = place[c.track]++;
        scenes = std::max(scenes, scene + 1);
        if (s.scenes.size() < scenes) {
            engine::SetScene sc;
            sc.id = static_cast<engine::SceneId>(scenes);
            sc.contents.slots.assign(n, engine::no_clip);
            s.scenes.push_back(std::move(sc));
        }
        s.scenes[scene].contents.slots[c.track] = id;
    }
    s.row.present = true;
    const std::array<const char*, n> names{"KICK", "SNARE", "HATS", "BASS", "VOX", "PERC", "RISER"};
    const std::array<std::uint32_t, n> colours{0, 1, 2, 3, 4, 5, 6};
    for (std::size_t t = 0; t < n; ++t) {
        s.row.tracks.push_back({static_cast<std::uint32_t>(t), names[t], colours[t]});
    }
    engine::clamp_set_state(s);
    return s;
}

} // namespace pun::ui
