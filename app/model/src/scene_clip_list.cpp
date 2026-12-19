// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/scene_clip_list.hpp>

#include <pun/ui/clip_bar.hpp>
#include <pun/ui/scenes_view.hpp>

#include <algorithm>
#include <bitset>
#include <cmath>
#include <limits>

namespace pun::ui {

namespace {

const char* const dot = " \xc2\xb7 ";      // " · "
const char* const mid = "\xc2\xb7";         // "·"
const char* const play = "\xe2\x96\xb6 ";   // "▶ "
constexpr std::size_t none = std::numeric_limits<std::size_t>::max();

std::string two_digits(std::size_t n)
{
    std::string s = std::to_string(n);
    return s.size() < 2 ? "0" + s : s;
}

// Where a clip is used.
struct Use {
    std::size_t first_scene = none;                       // any column
    std::array<std::size_t, max_tracks> first_in{};       // per column: its first scene (none: not in it)
    std::bitset<max_tracks> on_track;                     // the track's current clip (playing or waiting)
    std::bitset<max_tracks> playing;                      // playing there
    [[nodiscard]] bool used_on(std::size_t t) const noexcept { return on_track[t] || first_in[t] != none; }
};

Use use_of(const ViewModel::ScenesView& view, engine::ClipId id)
{
    Use u;
    u.first_in.fill(none);
    for (std::size_t i = 0; i < view.scenes.size(); ++i) {
        const auto& slots = view.scenes[i].contents.slots;
        for (std::size_t t = 0; t < slots.size() && t < max_tracks; ++t) {
            if (slots[t] == id) {
                u.first_scene = std::min(u.first_scene, i);
                u.first_in[t] = std::min(u.first_in[t], i);
            }
        }
    }
    for (std::size_t t = 0; t < max_tracks; ++t) {
        u.on_track[t] = view.tracks[t].current() == id;
        u.playing[t] = view.tracks[t].playing == id;
    }
    return u;
}

// Order on a track: playing, waiting, then in its column by the first
// scene, then the rest; by id last.
auto order_on(std::size_t t)
{
    return [t](const std::pair<const ViewModel::SceneClip*, Use>& a, const std::pair<const ViewModel::SceneClip*, Use>& b) {
        const auto key = [t](const Use& u) {
            const int group = u.playing[t] ? 0 : u.on_track[t] ? 1 : u.first_in[t] != none ? 2 : 3;
            return std::pair<int, std::size_t>(group, u.first_in[t]);
        };
        const auto ka = key(a.second);
        const auto kb = key(b.second);
        return ka != kb ? ka < kb : a.first->id < b.first->id;
    };
}

} // namespace

// ---------------------------------------------------------------------------
// Sizes

namespace scene_list {

int width_for(int frame_width) noexcept
{
    return frame_width >= 1920 ? 520 : 480;
}

int rows_for(int frame_width) noexcept
{
    return frame_width >= 1920 ? 7 : 5;
}

int height_for(int rows) noexcept
{
    return 2 * border + title_h + chips_h + rows * row_h + foot_h;
}

} // namespace scene_list

// ---------------------------------------------------------------------------
// The list

std::string clip_where(const ViewModel::ScenesView& view, engine::ClipId clip)
{
    std::vector<std::size_t> in;
    for (std::size_t i = 0; i < view.scenes.size(); ++i) {
        const auto& slots = view.scenes[i].contents.slots;
        if (std::find(slots.begin(), slots.end(), clip) != slots.end()) {
            in.push_back(i);
        }
    }
    if (in.empty()) {
        return "NOT IN A SCENE";
    }
    std::string s = "IN ";
    for (std::size_t k = 0; k < in.size() && k < scene_list::where_max; ++k) {
        s += (k > 0 ? mid : "") + scene_number(in[k]);
    }
    if (in.size() > scene_list::where_max) {
        s += " +" + std::to_string(in.size() - scene_list::where_max);
    }
    return s;
}

ClipListSection ClipList::section_of(std::size_t row) const noexcept
{
    return row < rows.size() ? rows[row].section : ClipListSection::new_clip;
}

std::optional<std::size_t> ClipList::row_at(int y) const noexcept
{
    for (const auto& it : items) {
        if (it.kind == ClipListItem::Kind::row && y >= it.y && y < it.y + it.h) {
            return it.row;
        }
    }
    return std::nullopt;
}

const ClipListItem* ClipList::item_of(std::size_t row) const noexcept
{
    for (const auto& it : items) {
        if (it.kind == ClipListItem::Kind::row && it.row == row) {
            return &it;
        }
    }
    return nullptr;
}

std::size_t ClipList::first_cursor() const noexcept
{
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].current) {
            return i;
        }
    }
    return 0;
}

ClipList build_clip_list(const ClipListInput& in)
{
    ClipList list;
    static const ViewModel::ScenesView no_view;
    const auto& view = in.view != nullptr ? *in.view : no_view;
    const auto scene_index = view.index_of(in.scene);
    const std::string scene_no = scene_index < view.scenes.size() ? scene_number(scene_index) : std::string("--");

    // The cell's track as the row names it.
    ClipListTrack cell;
    cell.engine_track = in.track;
    cell.number = "T" + two_digits(in.track + 1);
    cell.colour = static_cast<std::uint8_t>(in.track % 8);
    for (const auto& t : in.tracks) {
        if (t.engine_track == in.track) {
            cell = t;
        }
    }
    const bool changing = in.current != engine::no_clip;
    const bool playing = scene_index < view.scenes.size() && view.launch.playing == in.scene;
    list.title = (changing ? std::string("CHANGE CLIP") + dot : std::string()) + "SCENE " + scene_no + dot + cell.label();
    if (changing) {
        const auto it = std::find_if(in.clips.begin(), in.clips.end(), [&](const auto& c) { return c.id == in.current; });
        list.sub = "NOW " + (it != in.clips.end() ? it->name : std::string("A CLIP")) + dot + "A PICK SHARES ANOTHER CLIP";
    } else {
        list.sub = std::string("A PICK SHARES THE CLIP HERE") + dot +
                   (playing ? "IT LAUNCHES AT THE QUANTIZE" : "NOTHING LAUNCHES");
    }
    list.anchor = changing ? "CHANGING" : "PICKING";
    list.anchor_sub = "SCENE " + scene_no + dot + cell.number;
    list.chips = {"NEW", cell.number, "TRACKS", "RECENT"};

    int y = 0;
    const auto header = [&](ClipListItem::Kind kind, ClipListSection section, std::string label, int colour) {
        ClipListItem it;
        it.kind = kind;
        it.section = section;
        it.label = std::move(label);
        it.colour = colour;
        it.y = y;
        it.h = kind == ClipListItem::Kind::section ? scene_list::section_h : scene_list::group_h;
        y += it.h;
        list.items.push_back(std::move(it));
    };
    const auto add_row = [&](ClipListRow row) {
        auto& start = list.starts[static_cast<std::size_t>(row.section)];
        if (!start) {
            start = list.rows.size();
        }
        ClipListItem it;
        it.kind = ClipListItem::Kind::row;
        it.section = row.section;
        it.colour = row.colour;
        it.row = list.rows.size();
        it.y = y;
        it.h = scene_list::row_h;
        y += it.h;
        list.items.push_back(std::move(it));
        list.rows.push_back(std::move(row));
    };
    const auto clip_row = [&](const ViewModel::SceneClip& c, const Use& u, ClipListSection section, std::size_t track,
                              int colour, const std::string& prefix) {
        ClipListRow r;
        r.kind = ClipPickKind::set_clip;
        r.section = section;
        r.clip = c.id;
        r.name = c.name;
        r.colour = colour;
        const std::string length = length_text(c.beats, in.meter);
        r.sub = prefix + length + (c.linked ? std::string(dot) + "LINKED" : std::string());
        r.on_track = u.on_track[in.track];
        r.current = c.id == in.current;
        if (r.current) {
            r.sub = "IN THIS CELL NOW";
        }
        r.where = (track < max_tracks && u.playing[track] ? std::string(play) : std::string()) + clip_where(view, c.id);
        r.show_steps = true;
        r.steps = c.first_bar;
        r.step_count = c.first_bar_steps;
        return r;
    };

    // 1. + NEW CLIP.
    {
        ClipListRow r;
        r.kind = ClipPickKind::new_clip;
        r.section = ClipListSection::new_clip;
        r.name = "+ NEW CLIP";
        const std::uint32_t meter = in.meter == 0 ? engine::clip_beats_per_bar : in.meter;
        r.sub = "EMPTY" + std::string(dot) + "1 BAR" + dot + std::to_string(meter) + "/4";
        r.show_steps = true;
        r.step_count = std::min<std::uint32_t>(meter * 4, 16);
        add_row(std::move(r));
    }

    // Every clip and its uses.
    std::vector<std::pair<const ViewModel::SceneClip*, Use>> clips;
    clips.reserve(in.clips.size());
    for (const auto& c : in.clips) {
        clips.emplace_back(&c, use_of(view, c.id));
    }

    // 2. This track's.
    std::vector<std::pair<const ViewModel::SceneClip*, Use>> mine;
    std::vector<std::pair<const ViewModel::SceneClip*, Use>> others;
    for (const auto& c : clips) {
        (in.track < max_tracks && c.second.used_on(in.track) ? mine : others).push_back(c);
    }
    std::sort(mine.begin(), mine.end(), order_on(in.track));
    if (!mine.empty()) {
        header(ClipListItem::Kind::section, ClipListSection::this_track, "ON " + cell.label() + dot + "THIS TRACK", cell.colour);
        for (const auto& [c, u] : mine) {
            add_row(clip_row(*c, u, ClipListSection::this_track, in.track, cell.colour, ""));
        }
    }

    // 3. The other tracks', under the first track of the row each is used on.
    if (!others.empty()) {
        header(ClipListItem::Kind::section, ClipListSection::other_tracks,
               "OTHER TRACKS" + std::string(dot) + "PLAYS ON " + cell.number + "'S SOUND", clip_list_green);
        std::vector<bool> placed(others.size(), false);
        for (const auto& t : in.tracks) {
            if (t.engine_track == in.track || t.engine_track >= max_tracks) {
                continue;
            }
            std::vector<std::pair<const ViewModel::SceneClip*, Use>> group;
            for (std::size_t k = 0; k < others.size(); ++k) {
                if (!placed[k] && others[k].second.used_on(t.engine_track)) {
                    placed[k] = true;
                    group.push_back(others[k]);
                }
            }
            if (group.empty()) {
                continue;
            }
            std::sort(group.begin(), group.end(), order_on(t.engine_track));
            header(ClipListItem::Kind::group, ClipListSection::other_tracks, t.label(), t.colour);
            for (const auto& [c, u] : group) {
                add_row(clip_row(*c, u, ClipListSection::other_tracks, t.engine_track, t.colour, t.number + dot));
            }
        }
        std::vector<std::pair<const ViewModel::SceneClip*, Use>> rest;
        for (std::size_t k = 0; k < others.size(); ++k) {
            if (!placed[k]) {
                rest.push_back(others[k]);
            }
        }
        if (!rest.empty()) {
            std::sort(rest.begin(), rest.end(), [](const auto& a, const auto& b) {
                return a.second.first_scene != b.second.first_scene ? a.second.first_scene < b.second.first_scene
                                                                    : a.first->id < b.first->id;
            });
            header(ClipListItem::Kind::group, ClipListSection::other_tracks, "NOT ON A TRACK", clip_list_green);
            for (const auto& [c, u] : rest) {
                add_row(clip_row(*c, u, ClipListSection::other_tracks, none, clip_list_green, ""));
            }
        }
    }

    // 4. RECENT CLIPS.
    if (!in.recent.empty()) {
        header(ClipListItem::Kind::section, ClipListSection::recent, "RECENT CLIPS" + std::string(dot) + "EARLIER SETS",
               clip_list_lavender);
        for (std::size_t k = 0; k < in.recent.size(); ++k) {
            const auto& e = in.recent[k];
            ClipListRow r;
            r.kind = ClipPickKind::recent;
            r.section = ClipListSection::recent;
            r.recent = k;
            r.name = e.name;
            r.colour = clip_list_lavender;
            r.sub = "LIBRARY" + std::string(dot) + length_text(e.beats, in.meter);
            r.where = kept_when(e.kept_at_unix_ms, in.now_unix_ms);
            r.notes = e.notes;
            add_row(std::move(r));
        }
    }
    list.content_h = y;
    return list;
}

// ---------------------------------------------------------------------------
// The cursor and the scroll

std::size_t clip_list_move(const ClipList& list, std::size_t cursor, int delta) noexcept
{
    if (list.rows.empty()) {
        return 0;
    }
    const auto last = static_cast<long long>(list.rows.size()) - 1;
    return static_cast<std::size_t>(std::clamp(static_cast<long long>(cursor) + delta, 0LL, last));
}

std::size_t clip_list_jump(const ClipList& list, std::size_t cursor, int dir) noexcept
{
    if (list.rows.empty()) {
        return 0;
    }
    cursor = std::min(cursor, list.rows.size() - 1);
    const auto here = static_cast<std::size_t>(list.section_of(cursor));
    if (dir > 0) {
        for (std::size_t s = here + 1; s < clip_list_sections; ++s) {
            if (list.starts[s]) {
                return *list.starts[s];
            }
        }
        return cursor;
    }
    if (dir < 0) {
        if (list.starts[here] && *list.starts[here] < cursor) {
            return *list.starts[here];
        }
        for (std::size_t s = here; s-- > 0;) {
            if (list.starts[s]) {
                return *list.starts[s];
            }
        }
    }
    return cursor;
}

std::optional<std::size_t> clip_list_start(const ClipList& list, ClipListSection section) noexcept
{
    return list.starts[static_cast<std::size_t>(section)];
}

int clip_list_clamp_scroll(const ClipList& list, int scroll, int body_h) noexcept
{
    return std::clamp(scroll, 0, std::max(0, list.content_h - body_h));
}

int clip_list_scroll_for(const ClipList& list, std::size_t cursor, int scroll, int body_h) noexcept
{
    const auto* it = list.item_of(cursor);
    if (it == nullptr) {
        return clip_list_clamp_scroll(list, scroll, body_h);
    }
    // Under the pinned header (NEW has none: the top).
    const int room = it->section == ClipListSection::new_clip ? 0 : scene_list::section_h;
    if (it->y - room < scroll) {
        scroll = it->y - room;
    } else if (it->y + it->h > scroll + body_h) {
        scroll = it->y + it->h - body_h;
    }
    return clip_list_clamp_scroll(list, scroll, body_h);
}

const ClipListItem* clip_list_pinned(const ClipList& list, int scroll) noexcept
{
    if (scroll <= 0) {
        return nullptr;
    }
    const ClipListItem* pinned = nullptr;
    for (const auto& it : list.items) {
        if (it.kind == ClipListItem::Kind::section && it.y <= scroll) {
            pinned = &it;
        }
    }
    return pinned != nullptr && pinned->y == scroll ? nullptr : pinned;
}

// ---------------------------------------------------------------------------
// Placement

ClipListPlacement place_clip_list(Rect cell, int frame_w, int frame_h) noexcept
{
    using namespace scene_list;
    ClipListPlacement p;
    const int w = std::min(width_for(frame_w), std::max(0, frame_w - 2 * margin));
    const int most = rows_for(frame_w);
    const int below = cell.bottom() + gap;   // the list's top, down
    const int above = cell.y - gap;          // its bottom, up
    const int room_below = frame_h - margin - below;
    const int room_above = above - margin;
    const auto fit = [&](int room) { return std::clamp((room - height_for(0)) / row_h, min_rows, most); };
    if (height_for(most) <= room_below) {
        p.down = true;
        p.rows = most;
    } else if (height_for(most) <= room_above) {
        p.down = false;
        p.rows = most;
    } else {
        p.down = room_below >= room_above;
        p.rows = fit(p.down ? room_below : room_above);
    }
    const int h = height_for(p.rows);
    int y = p.down ? below : above - h;
    y = std::clamp(y, 0, std::max(0, frame_h - h));
    int x = cell.x;
    if (x + w > frame_w - margin) {
        x = cell.right() - w;
        p.right_aligned = true;
        if (x < margin) {
            x = frame_w - margin - w;
        }
    }
    x = std::max(0, x);
    p.list = {x, y, w, h};
    p.bridge = {cell.x + 20, p.down ? cell.bottom() : cell.y - gap, std::max(0, cell.w - 40), gap};
    return p;
}

ClipListLayout layout_clip_list(int width, int rows) noexcept
{
    using namespace scene_list;
    ClipListLayout l;
    const int inner = std::max(0, width - 2 * border);
    l.title = {border, border, inner, title_h};
    l.close = {border + inner - close_w, border, close_w, title_h};
    const int chips_y = border + title_h;
    const int chip_w = std::max(0, (inner - 12 - 3 * 4) / 4);
    for (std::size_t k = 0; k < l.chips.size(); ++k) {
        l.chips[k] = {border + 6 + static_cast<int>(k) * (chip_w + 4), chips_y, chip_w, chips_h - 6};
    }
    l.body = {border, chips_y + chips_h, inner, rows * row_h};
    l.foot = {border, l.body.bottom(), inner, foot_h};
    return l;
}

ClipRowLayout layout_clip_row(int width, int hear_w) noexcept
{
    using namespace scene_list;
    ClipRowLayout l;
    const int h = row_h;
    hear_w = std::clamp(hear_w, 0, width);
    l.hear = hear_w > 0 ? Rect{width - hear_w, 0, hear_w, h} : Rect{};
    const int end = width - hear_w - 8;
    const int where_w = width >= 500 ? 104 : 88;
    l.where = {end - where_w, 0, where_w, h};
    constexpr int steps_w = 16 * 8 - 2;
    l.steps = {l.where.x - 10 - steps_w, (h - 12) / 2, steps_w, 12};
    l.stripe = {0, 0, 8, h};
    l.text = {18, 0, std::max(0, l.steps.x - 10 - 18), h};
    return l;
}

// ---------------------------------------------------------------------------
// The controller

namespace {
struct ActionName {
    ClipListAction action;
    std::string_view name;
};
constexpr std::array<ActionName, clip_list_action_count> action_names{{
    {ClipListAction::turn, "scene_list_turn"},
    {ClipListAction::prev, "scene_list_prev"},
    {ClipListAction::next, "scene_list_next"},
    {ClipListAction::pick, "scene_list_pick"},
    {ClipListAction::shift, "scene_list_shift"},
    {ClipListAction::close, "scene_list_close"},
    {ClipListAction::jump_new, "scene_list_new"},
    {ClipListAction::jump_track, "scene_list_track"},
    {ClipListAction::jump_tracks, "scene_list_tracks"},
    {ClipListAction::jump_recent, "scene_list_recent"},
    {ClipListAction::hear, "scene_list_hear"},
}};
} // namespace

std::string_view clip_list_action_name(ClipListAction action) noexcept
{
    for (const auto& a : action_names) {
        if (a.action == action) {
            return a.name;
        }
    }
    return {};
}

std::optional<ClipListAction> parse_clip_list_action(std::string_view name) noexcept
{
    for (const auto& a : action_names) {
        if (a.name == name) {
            return a.action;
        }
    }
    return std::nullopt;
}

bool is_clip_list_value_action(std::string_view name) noexcept
{
    return name == clip_list_action_name(ClipListAction::turn);
}

int ClipListTurn::turn(float value) noexcept
{
    value = std::clamp(value, 0.0f, 1.0f);
    if (last_ < 0.0f) {
        last_ = value;
        return 0;
    }
    const int rows = static_cast<int>(std::lround((value - last_) * 127.0f));
    last_ += static_cast<float>(rows) / 127.0f; // the remainder stays for the next message
    if (value <= 0.0f || value >= 1.0f) {
        last_ = value; // at an end: the knob can't push further
    }
    return rows;
}

// ---------------------------------------------------------------------------
// A pick

ClipPickResult pick_clip_into(ViewModel& model, engine::SceneId scene, std::size_t track, const ClipListRow& row,
                              const engine::ClipContents* loaded, std::uint32_t meter)
{
    ClipPickResult r;
    if (model.scenes().find(scene) == nullptr || row.current) {
        return r;
    }
    // Issue #460: one step of the set's UNDO, a clip made with the slot it
    // fills ("PUT T02 VERSE"); undone, the slot as it was and the new clip
    // gone once nothing uses it.
    const std::size_t n = track + 1;
    SetHistory::Transaction step(model.history(),
                                 (n < 10 ? "PUT T0" : "PUT T") + std::to_string(n) + " " +
                                     model.scenes().find(scene)->contents.name,
                                 UndoScope{.clips = true, .scenes = true});
    engine::ClipId clip = engine::no_clip;
    switch (row.kind) {
    case ClipPickKind::set_clip: clip = row.clip; break;
    case ClipPickKind::new_clip: {
        engine::ClipContents c; // named CLIP_<id> by the store
        c.beats = engine::clip_beats_for_bars(1, meter);
        clip = model.create_clip(std::move(c));
        break;
    }
    case ClipPickKind::recent:
        if (loaded == nullptr) {
            return r;
        }
        clip = model.create_clip(*loaded);
        break;
    }
    if (clip == engine::no_clip) {
        return r;
    }
    r.clip = clip;
    r.changed = static_cast<bool>(model.set_scene_slot(scene, track, clip));
    if (r.changed) {
        const auto& v = model.scenes();
        const auto playing = v.launch.playing != engine::no_scene ? v.launch.playing : model.state().scene.playing;
        if (playing == scene) {
            r.launched = model.launch_cell(scene, track); // at the cell's quantize, as a tap on it
        }
    }
    return r;
}

// ---------------------------------------------------------------------------
// HEAR

bool clip_list_can_hear(const ClipListRow& row) noexcept
{
    return row.kind == ClipPickKind::set_clip && row.clip != engine::no_clip;
}

void ClipListHear::clear() noexcept
{
    clip_ = engine::no_clip;
    track_ = 0;
    state_ = engine::HearState::waiting;
    on_cue_ = false;
    seen_ = false;
}

ClipListHear::Result ClipListHear::toggle(ViewModel& model, std::size_t track, const ClipListRow& row, bool cue_live,
                                          double now_ms)
{
    if (!clip_list_can_hear(row)) {
        return Result::none;
    }
    if (active() && clip_ == row.clip && track_ == track) {
        (void)stop(model);
        return Result::stopped;
    }
    if (!model.start_hear(track, row.clip)) { // replaces the one running, if any
        return Result::refused;
    }
    clip_ = row.clip;
    track_ = track;
    state_ = engine::HearState::waiting; // until the engine says
    on_cue_ = cue_live;
    seen_ = false;
    asked_ms_ = now_ms;
    return Result::started;
}

bool ClipListHear::stop(ViewModel& model)
{
    if (!active()) {
        return false;
    }
    (void)model.stop_hear(); // a full queue: the engine's next stop (STOP ALL, PANIC, the list again) ends it
    clear();
    return true;
}

bool ClipListHear::poll(const engine::HearStatus& status, double now_ms) noexcept
{
    if (!active()) {
        return false;
    }
    if (status.state != engine::HearState::off && status.clip == clip_ && status.track == track_) {
        const bool changed = !seen_ || status.state != state_ || status.on_cue != on_cue_;
        seen_ = true;
        state_ = status.state;
        on_cue_ = status.on_cue;
        return changed;
    }
    if (seen_ || now_ms - asked_ms_ > answer_ms) {
        clear(); // the engine stopped it (STOP ALL, PANIC, its clip gone), or never took it
        return true;
    }
    return false; // asked; the engine hasn't run a block since
}

ClipHearLook ClipListHear::look(const ClipListRow& row) const noexcept
{
    if (!clip_list_can_hear(row)) {
        return ClipHearLook::none;
    }
    if (!active() || row.clip != clip_) {
        return ClipHearLook::idle;
    }
    return state_ == engine::HearState::playing ? ClipHearLook::playing : ClipHearLook::waiting;
}

std::string ClipListHear::line(std::string_view name) const
{
    if (!active()) {
        return {};
    }
    const std::string where = on_cue_ ? " ON CUE" : " ON MAIN \xc2\xb7 THE AUDIENCE HEARS IT";
    if (state_ == engine::HearState::playing) {
        return "HEARING " + std::string(name) + where;
    }
    return std::string(name) + " FROM THE NEXT BAR" + where;
}

} // namespace pun::ui
