#include <pun/ui/scenes_view.hpp>

#include <pun/ui/clip_bar.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>

namespace pun::ui {

namespace {

const char* const dot = " \xc2\xb7 ";        // " · "
const char* const arrow = " \xe2\x96\xb8 ";  // " ▸ "
const char* const times = "\xc3\x97";         // "×"

std::string two_digits(std::size_t n)
{
    std::string s = std::to_string(n);
    return s.size() < 2 ? "0" + s : s;
}

std::optional<int> parse_int(std::string_view s)
{
    int v = 0;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc() || r.ptr != s.data() + s.size() || s.empty()) {
        return std::nullopt;
    }
    return v;
}

engine::ClipId slot_of(const ViewModel::SceneRow& scene, std::size_t track) noexcept
{
    return track < scene.contents.slots.size() ? scene.contents.slots[track] : engine::no_clip;
}

// The playing scene: the polled launch state, else the events'.
engine::SceneId playing_scene(const ViewModel::ScenesView& view, const ViewState& state) noexcept
{
    return view.launch.playing != engine::no_scene ? view.launch.playing : state.scene.playing;
}

} // namespace

// ---------------------------------------------------------------------------
// Layout

ScenesLayout layout_scenes(int width, int height) noexcept
{
    ScenesLayout l;
    l.width = width;
    l.height = height;
    l.row = layout_tracks_row(width);
    l.columns = l.row.visible;
    l.stop_all = {l.row.add.x, 0, l.row.add.w, scenes::stop_h};
    l.put = {l.row.mute.x, 0, l.row.mute.w, scenes::stop_h};
    const int top = scenes::stop_h + scenes::stop_gap;
    l.grid = {0, top, width, std::max(0, height - top)};
    l.rows = std::max(1, (l.grid.h + scenes::row_gap) / scenes::row_pitch);
    l.launch_x = l.row.add.x;
    return l;
}

Rect stop_rect(const ScenesLayout& layout, int column) noexcept
{
    const Rect c = cell_rect(layout.row, column);
    return {c.x, 0, c.w, scenes::stop_h};
}

Rect scene_row_rect(const ScenesLayout& layout, int row) noexcept
{
    return {0, layout.grid.y + row * scenes::row_pitch, layout.row.mute.right(), scenes::row_h};
}

Rect scene_cell_rect(const ScenesLayout& layout, int row, int column) noexcept
{
    const Rect c = cell_rect(layout.row, column);
    return {c.x, layout.grid.y + row * scenes::row_pitch, c.w, scenes::row_h};
}

Rect launch_rect(const ScenesLayout& layout, int row) noexcept
{
    return {layout.launch_x, layout.grid.y + row * scenes::row_pitch, tracks::fixed_w, scenes::row_h};
}

Rect play_rect(const ScenesLayout& layout, int row) noexcept
{
    const Rect r = launch_rect(layout, row);
    return {r.x, r.y, scenes::play_w, r.h};
}

Rect info_rect(const ScenesLayout& layout, int row) noexcept
{
    const Rect r = launch_rect(layout, row);
    return {r.x + scenes::play_w + 4, r.y, r.w - scenes::play_w - 4, r.h};
}

Rect pin_rect(const ScenesLayout& layout, bool top) noexcept
{
    const int y = top ? layout.grid.y : layout.grid.y + layout.rows * scenes::row_pitch - scenes::row_gap - scenes::tab_h;
    return {layout.launch_x, y, tracks::fixed_w, scenes::tab_h};
}

// ---------------------------------------------------------------------------
// Texts

std::string scene_number(std::size_t index)
{
    return two_digits(index + 1);
}

std::string bars_text(std::uint32_t bars)
{
    return std::to_string(bars) + (bars == 1 ? " BAR" : " BARS");
}

std::string quantize_text(engine::LaunchQuantize quantize)
{
    return std::string(quantize_name(quantize)); // the CLIP BAR's words: GLOBAL, BAR, BEAT, NOW
}

std::string then_text(const engine::SceneContents& scene, const ViewModel::ScenesView& view)
{
    switch (scene.then) {
    case engine::SceneThen::loop: return "LOOP";
    case engine::SceneThen::next: return "NEXT";
    case engine::SceneThen::stop: return "STOP";
    case engine::SceneThen::go_to: {
        const auto i = view.index_of(scene.go_to);
        return i < view.scenes.size() ? "GO TO " + scene_number(i) : std::string("GO TO ?");
    }
    }
    return "LOOP";
}

std::string follow_text(const ViewModel::SceneRow& scene, const ViewModel::ScenesView& view)
{
    std::string s = scene.contents.is_auto() ? "AUTO " + bars_text(scene.length_bars) : bars_text(scene.length_bars);
    s += arrow;
    s += then_text(scene.contents, view);
    if (scene.contents.repeat > 1) {
        s += " ";
        s += times;
        s += std::to_string(scene.contents.repeat);
    }
    return s;
}

std::string scene_title(const ViewModel::ScenesView& view, engine::SceneId scene)
{
    const auto i = view.index_of(scene);
    if (i >= view.scenes.size()) {
        return {};
    }
    return scene_number(i) + " " + view.scenes[i].contents.name;
}

int beats_to_go(engine::LaunchQuantize quantize, const TransportView& transport) noexcept
{
    switch (quantize) {
    case engine::LaunchQuantize::immediate: return 0;
    case engine::LaunchQuantize::beat: return 1;
    case engine::LaunchQuantize::project:
    case engine::LaunchQuantize::bar: break;
    }
    const auto bpb = static_cast<int>(std::max<std::uint32_t>(1, transport.beats_per_bar));
    return bpb - static_cast<int>(transport.beat % static_cast<std::uint32_t>(bpb));
}

// ---------------------------------------------------------------------------
// The launch column

engine::SceneId follow_next(const ViewModel::ScenesView& view, const ViewState& state) noexcept
{
    const auto playing = playing_scene(view, state);
    const auto& s = state.scene;
    if (playing == engine::no_scene || s.playing != playing || s.bars == 0) {
        return engine::no_scene;
    }
    const bool last_bar = s.bar + 1u >= s.bars && s.pass + 1u >= std::max<std::uint8_t>(1, s.repeats);
    if (!last_bar || s.then_scene == playing || view.launch.pending != engine::no_scene || view.launch.stop_pending) {
        return engine::no_scene; // LOOP, or a hand launch overrides THEN (0100)
    }
    return s.then_scene;
}

SceneRowLook scene_row_look(const ViewModel::ScenesView& view, std::size_t index, const ViewState& state, bool blink_on)
{
    SceneRowLook l;
    if (index >= view.scenes.size()) {
        return l;
    }
    const auto& scene = view.scenes[index];
    l.number = scene_number(index);
    l.name = cut_name(scene.contents.name, scenes::name_max_shown);
    l.follow = follow_text(scene, view);
    const auto playing = playing_scene(view, state);
    if (view.launch.pending == scene.id) {
        l.play = ScenePlay::pending;
        l.armed_fill = blink_on;
        const auto q = static_cast<engine::LaunchQuantize>(state.scene.pending == scene.id ? state.scene.pending_quantize : 0);
        const auto resolved = q == engine::LaunchQuantize::project
                                  ? (scene.contents.quantize == engine::LaunchQuantize::project ? engine::LaunchQuantize::bar
                                                                                               : scene.contents.quantize)
                                  : q;
        const int to_go = beats_to_go(resolved, state.transport);
        l.play_text = to_go > 0 ? std::to_string(to_go) + " TO GO" : std::string("NOW");
        l.status = resolved == engine::LaunchQuantize::beat        ? "WAIT" + std::string(dot) + "NEXT BEAT"
                   : resolved == engine::LaunchQuantize::immediate ? "WAIT" + std::string(dot) + "NOW"
                                                                   : "WAIT" + std::string(dot) + "NEXT BAR";
        return l;
    }
    if (playing == scene.id) {
        l.play = ScenePlay::playing;
        l.play_text = "PLAYING";
        const auto& s = state.scene;
        const std::string who = s.source == static_cast<std::uint8_t>(engine::SceneLaunchSource::follow) ? "FOLLOW" : "HAND";
        if (s.playing == scene.id && s.bars > 0) {
            const auto repeats = std::max<std::uint32_t>(1, s.repeats);
            l.status = who + dot + "BAR " + std::to_string(s.bar + 1u) + "/" + std::to_string(s.bars);
            if (repeats > 1) {
                l.status += dot + std::to_string(s.pass + 1u) + "/" + std::to_string(repeats);
            }
            const auto total = static_cast<float>(s.bars) * static_cast<float>(repeats);
            l.progress = std::clamp((static_cast<float>(s.pass) * static_cast<float>(s.bars) + static_cast<float>(s.bar) + 1.0f) / total,
                                    0.0f, 1.0f);
            // The last bar: where THEN goes on the coming bar line.
            if (s.bar + 1u >= s.bars && s.pass + 1u >= repeats && s.then_scene != scene.id && !view.launch.waiting()) {
                l.status = s.then_scene == engine::no_scene ? std::string("THEN") + arrow + "STOP"
                                                            : std::string("THEN") + arrow + scene_title(view, s.then_scene);
            }
        } else {
            l.status = who;
        }
        return l;
    }
    if (follow_next(view, state) == scene.id) {
        l.status = "FOLLOW NEXT";
        l.status_dashed = true;
        return l;
    }
    l.status = "Q " + quantize_text(scene.contents.quantize);
    return l;
}

// ---------------------------------------------------------------------------
// A cell

SceneCellLook scene_cell_look(const ViewModel::ScenesView& view, std::size_t scene_index, std::size_t track,
                              const ViewState& state, const SceneCellContext& context)
{
    SceneCellLook l;
    if (scene_index >= view.scenes.size() || track >= max_tracks) {
        return l;
    }
    const auto& scene = view.scenes[scene_index];
    const auto slot = slot_of(scene, track);
    const auto& tc = view.tracks[track];
    const auto& tv = state.tracks[track];
    const auto* clip = view.clip(slot);
    if (slot == engine::no_clip || clip == nullptr) {
        if (context.put && context.put_clip != engine::no_clip) {
            l.kind = SceneCellKind::put_target;
            l.dashed = true;
            l.name = "+ PUT";
            if (const auto* p = view.clip(context.put_clip)) {
                l.meta = cut_name(p->name, scenes::name_max_shown);
            }
        }
        return l;
    }
    l.kind = SceneCellKind::clip;
    l.name = cut_name(clip->name, scenes::name_max_shown);
    l.meta = bars_text(clip->bars);
    l.show_steps = true;
    l.steps = clip->first_bar;
    if (clip->linked) {
        l.tag = "LNK";
        l.tag_filled = true;
    } else if (clip->uses > 1) {
        l.tag = std::string(times) + std::to_string(clip->uses);
    }

    const auto playing = playing_scene(view, state);
    const bool sounding = tc.playing == slot && (tc.scene == scene.id || (tc.scene == engine::no_scene && playing == scene.id));
    const bool waiting_here = tc.pending == slot && tc.pending_scene == scene.id;
    const engine::LaunchQuantize q =
        clip->quantize == engine::LaunchQuantize::project ? engine::LaunchQuantize::bar : clip->quantize;
    const int to_go = beats_to_go(q, state.transport);
    const std::string go = to_go > 0 ? std::to_string(to_go) + " TO GO" : std::string("NOW");

    if (sounding) {
        l.filled = true;
        l.kind = SceneCellKind::playing;
        l.glyph = SceneGlyph::play;
        const auto steps_total = static_cast<std::uint32_t>(tv.steps);
        if (steps_total > 0 && tv.clip == slot) {
            const auto per_bar = std::max<std::uint32_t>(1, steps_total / std::max<std::uint32_t>(1, clip->bars));
            const auto step = static_cast<std::uint32_t>(tv.step) % steps_total;
            l.meta = std::to_string(step / per_bar + 1) + "/" + std::to_string(clip->bars) + dot + bars_text(clip->bars);
            l.playhead = static_cast<float>(step + 1) / static_cast<float>(steps_total);
        } else {
            l.meta = std::string("1/") + std::to_string(clip->bars) + dot + bars_text(clip->bars);
            l.playhead = 0.0f;
        }
        if (tv.recording || tv.rec_armed) {
            l.kind = SceneCellKind::recording;
            l.filled = false;
            l.glyph = SceneGlyph::rec;
            l.meta = std::string("REC") + dot + l.meta;
        } else if (tv.stop_pending && tc.pending == engine::no_clip) {
            l.kind = SceneCellKind::stop_pending;
            l.filled = context.blink_on; // fill and the dashed frame alternate on the beat
            l.dashed = !context.blink_on;
            l.glyph = SceneGlyph::stop;
            l.meta = "STOP" + std::string(dot) + go;
        } else if (tc.pending != engine::no_clip && tc.pending != slot) {
            l.kind = SceneCellKind::replaced;
            const auto* next = view.clip(tc.pending);
            l.next = "NEXT" + std::string(arrow) + (next != nullptr ? next->name : clip_text(tc.pending));
        } else if (waiting_here) {
            l.meta = "AGAIN" + std::string(dot) + go; // the scene relaunched: restarts at the point
        }
        return l;
    }
    if (waiting_here) {
        l.kind = SceneCellKind::pending;
        l.pending_fill = context.blink_on;
        l.glyph = SceneGlyph::wait;
        l.meta = "WAIT" + std::string(dot) + go;
        if (tv.rec_armed && state.selected == track) {
            l.kind = SceneCellKind::recording;
            l.glyph = SceneGlyph::rec;
        }
        return l;
    }
    return l;
}

StopLook stop_look(const ViewModel::ScenesView& view, std::size_t track, const ViewState& state) noexcept
{
    StopLook l;
    if (track >= max_tracks) {
        return l;
    }
    const auto& tc = view.tracks[track];
    l.lit = tc.playing != engine::no_clip;
    l.waiting = l.lit && state.tracks[track].stop_pending;
    return l;
}

// ---------------------------------------------------------------------------
// Pins

ScenePins scene_pins(const RowScroll& scroll, int rows, std::optional<std::size_t> playing,
                     std::optional<std::size_t> pending, std::optional<std::size_t> next)
{
    ScenePins pins;
    const auto first = scroll.offset();
    const auto end = first + static_cast<std::size_t>(std::max(1, rows));
    const auto consider = [&](std::optional<std::size_t> index, ScenePinKind kind) {
        if (!index) {
            return;
        }
        if (*index < first) {
            if (!pins.top) {
                pins.top = ScenePin{*index, kind};
            }
        } else if (*index >= end) {
            if (!pins.bottom) {
                pins.bottom = ScenePin{*index, kind};
            }
        }
    };
    consider(playing, ScenePinKind::playing);
    consider(pending, ScenePinKind::pending);
    consider(next, ScenePinKind::follow_next);
    return pins;
}

std::string pin_text(const ViewModel::ScenesView& view, const ScenePin& pin)
{
    if (pin.index >= view.scenes.size()) {
        return {};
    }
    const std::string title = scene_number(pin.index) + " " + cut_name(view.scenes[pin.index].contents.name, 10);
    switch (pin.kind) {
    case ScenePinKind::playing: return title + dot + "PLAYING";
    case ScenePinKind::pending: return title + dot + "WAIT";
    case ScenePinKind::follow_next: return title + dot + "NEXT";
    }
    return title;
}

// ---------------------------------------------------------------------------
// Scene edits

engine::SceneContents with_length(engine::SceneContents contents, std::uint32_t length_now, int delta)
{
    const auto from = static_cast<long long>(contents.is_auto() ? std::max<std::uint32_t>(1, length_now) : contents.bars);
    contents.bars = static_cast<std::uint32_t>(
        std::clamp<long long>(from + delta, 1, static_cast<long long>(engine::SceneContents::max_bars)));
    return contents;
}

engine::SceneContents with_auto(engine::SceneContents contents, std::uint32_t length_now)
{
    contents.bars = contents.is_auto() ? std::clamp<std::uint32_t>(length_now, 1, engine::SceneContents::max_bars)
                                       : engine::SceneContents::auto_bars;
    return contents;
}

engine::SceneContents with_next_then(engine::SceneContents contents)
{
    switch (contents.then) {
    case engine::SceneThen::loop: contents.then = engine::SceneThen::next; break;
    case engine::SceneThen::next: contents.then = engine::SceneThen::go_to; break;
    case engine::SceneThen::go_to: contents.then = engine::SceneThen::stop; break;
    case engine::SceneThen::stop: contents.then = engine::SceneThen::loop; break;
    }
    return contents;
}

engine::SceneContents with_go_to(engine::SceneContents contents, engine::SceneId self, const ViewModel::ScenesView& view,
                                 int direction)
{
    const auto n = view.scenes.size();
    if (n == 0) {
        return contents;
    }
    auto at = view.index_of(contents.go_to);
    if (at >= n) {
        at = view.index_of(self); // from itself
        if (at >= n) {
            at = 0;
        }
    }
    const auto step = direction < 0 ? n - 1 : 1;
    contents.go_to = view.scenes[(at + step) % n].id;
    contents.then = engine::SceneThen::go_to;
    return contents;
}

engine::SceneContents with_repeat(engine::SceneContents contents, int delta)
{
    contents.repeat = static_cast<std::uint32_t>(std::clamp<long long>(
        static_cast<long long>(contents.repeat) + delta, 1, static_cast<long long>(engine::SceneContents::max_repeat)));
    return contents;
}

engine::SceneContents with_next_quantize(engine::SceneContents contents)
{
    contents.quantize = next_quantize(contents.quantize);
    return contents;
}

// ---------------------------------------------------------------------------
// The strips

namespace {

// Lays `widths` out left to right from `x` on a line at `y`; returns the end.
int lay(std::initializer_list<std::pair<Rect*, int>> parts, int x, int y, int h)
{
    for (const auto& [r, w] : parts) {
        if (w <= 0) {
            *r = {};
            continue;
        }
        *r = {x, y, w, h};
        x += w + 4;
    }
    return x;
}

} // namespace

SceneStripLayout layout_scene_strip(int width) noexcept
{
    SceneStripLayout l;
    constexpr int h = scenes::line_h;
    constexpr int y2 = scenes::row_h - h;
    // Line 1: the fixed parts take 684 px and 13 gaps; the name 100..240, the
    // "reads as" line the rest (hidden under 60 px).
    constexpr int fixed = 44 + 72 + 44 + 64 + 84 + 44 + 76 + 44 + 44 + 52 + 44 + 72 + 13 * 4;
    const int avail = std::max(0, width - fixed - 4);
    const int name_w = std::clamp(avail, 100, 240);
    int reads_w = avail - name_w;
    if (reads_w < 60) {
        reads_w = 0;
    }
    lay({{&l.name, name_w}, {&l.len_minus, 44}, {&l.len, 72}, {&l.len_plus, 44}, {&l.auto_len, 64}, {&l.then, 84},
         {&l.go_prev, 44}, {&l.go_to, 76}, {&l.go_next, 44}, {&l.rep_minus, 44}, {&l.rep, 52}, {&l.rep_plus, 44},
         {&l.quantize, 72}, {&l.reads, reads_w}},
        0, 0, h);
    lay({{&l.chain, 96}, {&l.dup, 64}, {&l.move_up, 64}, {&l.move_down, 64}, {&l.undo, 64}, {&l.redo, 64}, {&l.del, 88}},
        0, y2, h);
    l.done = {std::max(0, width - 76), y2, 76, h};
    return l;
}

CellStripLayout layout_cell_strip(int width) noexcept
{
    CellStripLayout l;
    constexpr int h = scenes::line_h;
    constexpr int y2 = scenes::row_h - h;
    l.done = {std::max(0, width - 76), 0, 76, h};
    l.info = {0, 0, std::max(0, width - 76 - 4), h};
    lay({{&l.put, 168}, {&l.share, 112}, {&l.quantize, 96}, {&l.copy, 72}, {&l.paste, 152}, {&l.clear, 88}}, 0, y2, h);
    return l;
}

std::string cell_info(const ViewModel::ScenesView& view, engine::SceneId scene, std::size_t track, const std::string& track_label)
{
    const auto* s = view.find(scene);
    if (s == nullptr) {
        return {};
    }
    std::string text = "SCENE " + scene_title(view, scene) + dot + track_label;
    const auto* c = view.clip(slot_of(*s, track));
    if (c == nullptr) {
        return text + dot + "EMPTY";
    }
    text += dot + c->name + dot + bars_text(c->bars);
    text += c->linked ? std::string(dot) + "LINKED" : dot + std::string("USED BY ") + std::to_string(c->uses);
    return text;
}

// ---------------------------------------------------------------------------
// Actions

std::string scene_action_name(const SceneAction& a)
{
    switch (a.kind) {
    case SceneActionKind::launch: return "scene_launch_" + std::to_string(a.n);
    case SceneActionKind::slot: return "scene_slot_" + std::to_string(a.n);
    case SceneActionKind::cell: return "scene_cell_" + std::to_string(a.n) + "_" + std::to_string(a.m);
    case SceneActionKind::stop: return "scene_stop_" + std::to_string(a.n);
    case SceneActionKind::stop_all: return "scene_stop_all";
    case SceneActionKind::put: return "scene_put";
    case SceneActionKind::up: return "scene_up";
    case SceneActionKind::down: return "scene_down";
    case SceneActionKind::add: return "scene_add";
    }
    return {};
}

std::optional<SceneAction> parse_scene_action(std::string_view name)
{
    constexpr std::string_view prefix = "scene_";
    if (!name.starts_with(prefix)) {
        return std::nullopt;
    }
    const auto rest = name.substr(prefix.size());
    if (rest == "stop_all") {
        return SceneAction{SceneActionKind::stop_all};
    }
    if (rest == "put") {
        return SceneAction{SceneActionKind::put};
    }
    if (rest == "up") {
        return SceneAction{SceneActionKind::up};
    }
    if (rest == "down") {
        return SceneAction{SceneActionKind::down};
    }
    if (rest == "add") {
        return SceneAction{SceneActionKind::add};
    }
    const auto numbered = [&](std::string_view key, SceneActionKind kind) -> std::optional<SceneAction> {
        if (!rest.starts_with(key)) {
            return std::nullopt;
        }
        const auto n = parse_int(rest.substr(key.size()));
        if (!n || *n < 1 || *n > 999) {
            return std::nullopt;
        }
        return SceneAction{kind, *n};
    };
    if (auto a = numbered("launch_", SceneActionKind::launch)) {
        return a;
    }
    if (auto a = numbered("slot_", SceneActionKind::slot); a && a->n <= scenes::slot_keys) {
        return a;
    }
    if (auto a = numbered("stop_", SceneActionKind::stop); a && a->n <= static_cast<int>(max_tracks)) {
        return a;
    }
    if (rest.starts_with("cell_")) {
        const auto rc = rest.substr(5);
        const auto sep = rc.find('_');
        if (sep == std::string_view::npos) {
            return std::nullopt;
        }
        const auto r = parse_int(rc.substr(0, sep));
        const auto c = parse_int(rc.substr(sep + 1));
        if (r && c && *r >= 1 && *r <= scenes::slot_keys && *c >= 1 && *c <= static_cast<int>(tracks::slot_keys)) {
            return SceneAction{SceneActionKind::cell, *r, *c};
        }
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------
// Debug (--demo-scenes)

std::optional<ScenesDemo> parse_scenes_demo(std::string_view name)
{
    ScenesDemo d;
    d.name = std::string(name);
    if (name == "empty") {
        d.scenes = false;
    } else if (name == "grid") {
    } else if (name == "playing") {
        d.playing = 1;
    } else if (name == "pending") {
        d.playing = 1;
        d.pending = 3;
    } else if (name == "follow") {
        d.playing = 1;
        d.follow = true;
    } else if (name == "cell") {
        d.playing = 1;
        d.cells = true;
    } else if (name == "scrolled") {
        d.playing = 1;
        d.pending = 8;
        d.scroll_rows = 3;
        d.scroll_cells = 3;
    } else if (name == "put") {
        d.playing = 1;
        d.put = true;
    } else if (name == "strip") {
        d.playing = 1;
        d.strip_scene = 3;
    } else if (name == "cellstrip") {
        d.playing = 1;
        d.cell_strip_scene = 3;
    } else {
        return std::nullopt;
    }
    return d;
}

namespace {

struct DemoClip {
    const char* name;
    std::uint32_t bars;
    std::uint32_t pattern; // 16 bits: the first bar's steps
};

// Per track: the clips the demo scenes use.
constexpr std::array<std::array<DemoClip, 3>, 8> demo_clips{{
    {{{"KICK_4F", 1, 0x8888}, {"KICK_HALF", 1, 0x8080}, {"KICK_FILL", 1, 0x88AF}}},
    {{{"BASS_A", 2, 0x9249}, {"BASS_B", 2, 0xA529}, {"BASS_DROP", 4, 0x9A49}}},
    {{{"HATS_16", 1, 0xFFFF}, {"HATS_OFF", 1, 0x2222}, {"HATS_ROLL", 1, 0x2AFF}}},
    {{{"LEAD_HOOK", 4, 0x9259}, {"LEAD_ALT", 4, 0x8421}, {"LEAD_HI", 2, 0x9999}}},
    {{{"PAD_WIDE", 4, 0x8000}, {"PAD_DARK", 4, 0x8080}, {"PAD_RISE", 8, 0x8888}}},
    {{{"SNARE_2", 1, 0x0808}, {"SNARE_ROLL", 1, 0x08FF}, {"CLAP_2", 1, 0x0808}}},
    {{{"PERC_X", 2, 0x2492}, {"PERC_Y", 2, 0x4924}, {"SHAKER", 1, 0x5555}}},
    {{{"ARP_UP", 1, 0xAAAA}, {"ARP_DOWN", 1, 0xAAAA}, {"VOX_CHOP", 2, 0x8102}}},
}};

struct DemoScene {
    const char* name;
    std::uint32_t bars;
    engine::SceneThen then;
    int go_to; // index
    std::uint32_t repeat;
    std::array<int, 8> slots; // clip variant per track (-1: empty)
};

const std::array<DemoScene, 9> demo_scene_list{{
    {"INTRO", 4, engine::SceneThen::next, -1, 1, {-1, -1, 0, 0, -1, -1, -1, -1}},
    {"VERSE A", 8, engine::SceneThen::next, -1, 2, {0, 0, 0, 0, 0, 0, -1, -1}},
    {"BUILD", 4, engine::SceneThen::next, -1, 1, {0, 0, 2, 0, 2, 1, -1, 0}},
    {"DROP", 8, engine::SceneThen::loop, -1, 1, {0, 2, 0, 0, -1, 0, 0, 0}},
    {"BREAK", 4, engine::SceneThen::go_to, 1, 1, {-1, 1, 1, 1, 1, -1, -1, -1}},
    {"VERSE B", 0, engine::SceneThen::next, -1, 1, {0, 1, 0, 1, 1, 0, 0, 1}},
    {"OUTRO", 4, engine::SceneThen::stop, -1, 1, {1, -1, 1, -1, 1, -1, 1, -1}},
    {"FILL X", 1, engine::SceneThen::go_to, 3, 1, {2, -1, 2, -1, -1, 1, 2, -1}},
    {"DROP 2", 8, engine::SceneThen::next, -1, 1, {0, 2, 0, 2, -1, 2, 0, 2}},
}};

} // namespace

ScenesDemoSetup demo_scenes_setup(ViewModel& model, const ScenesDemo& demo)
{
    ScenesDemoSetup setup;
    if (!demo.scenes) {
        return setup;
    }
    std::array<std::array<engine::ClipId, 3>, 8> ids{};
    for (std::size_t t = 0; t < demo_clips.size(); ++t) {
        for (std::size_t v = 0; v < 3; ++v) {
            const auto& d = demo_clips[t][v];
            engine::ClipContents c;
            c.name = d.name;
            c.bars = d.bars;
            for (std::uint32_t bar = 0; bar < d.bars; ++bar) {
                for (std::uint32_t s = 0; s < 16; ++s) {
                    if ((d.pattern >> (15 - s)) & 1u) {
                        engine::ClipNote n;
                        n.pitch = static_cast<std::uint8_t>(48 + t * 3);
                        n.start = bar * engine::ticks_per_bar + s * engine::ticks_per_bar / 16;
                        n.length = engine::ticks_per_bar / 32;
                        c.notes.push_back(n);
                    }
                }
            }
            ids[t][v] = model.create_clip(std::move(c));
            setup.clips.push_back(ids[t][v]);
        }
    }
    (void)model.set_clip_linked_of(ids[3][0], true); // LEAD_HOOK: LINKED
    for (const auto& s : demo_scene_list) {
        engine::SceneContents c;
        c.name = s.name;
        c.bars = s.bars;
        c.then = s.then;
        c.repeat = s.repeat;
        c.slots.assign(max_tracks, engine::no_clip);
        for (std::size_t t = 0; t < 8; ++t) {
            if (s.slots[t] >= 0) {
                c.slots[t] = ids[t][static_cast<std::size_t>(s.slots[t])];
            }
        }
        setup.scenes.push_back(model.create_scene(std::move(c)));
    }
    // GO TO targets, now that the ids exist.
    for (std::size_t i = 0; i < demo_scene_list.size(); ++i) {
        if (demo_scene_list[i].go_to >= 0) {
            if (const auto* row = model.scenes().find(setup.scenes[i])) {
                auto c = row->contents;
                c.go_to = setup.scenes[static_cast<std::size_t>(demo_scene_list[i].go_to)];
                (void)model.edit_scene(setup.scenes[i], std::move(c));
            }
        }
    }
    setup.put_clip = ids[1][1]; // BASS_B
    return setup;
}

void demo_scenes_view(ViewModel::ScenesView& view, const ScenesDemo& demo, const ScenesDemoSetup& setup)
{
    if (setup.scenes.empty()) {
        return;
    }
    const auto row = [&](int index) -> const ViewModel::SceneRow* {
        return index >= 0 && static_cast<std::size_t>(index) < setup.scenes.size() ? view.find(setup.scenes[static_cast<std::size_t>(index)])
                                                                                   : nullptr;
    };
    if (const auto* p = row(demo.playing)) {
        view.launch.playing = p->id;
        for (std::size_t t = 0; t < max_tracks; ++t) {
            const auto slot = slot_of(*p, t);
            view.tracks[t].playing = slot;
            view.tracks[t].scene = slot != engine::no_clip ? p->id : engine::no_scene;
        }
    }
    if (const auto* q = row(demo.pending)) {
        view.launch.pending = q->id;
        for (std::size_t t = 0; t < max_tracks; ++t) {
            const auto slot = slot_of(*q, t);
            view.tracks[t].pending = slot;
            view.tracks[t].pending_scene = q->id;
        }
    }
    if (demo.cells) {
        // Track 2 plays BREAK's cell (launched alone); track 3 waits for
        // VERSE B's; track 1 records into what it plays.
        if (const auto* b = row(4)) {
            view.tracks[1].playing = slot_of(*b, 1);
            view.tracks[1].scene = b->id;
        }
        if (const auto* v = row(5)) {
            view.tracks[3].pending = slot_of(*v, 3);
            view.tracks[3].pending_scene = v->id;
        }
    }
}

void demo_scenes_state(ViewState& state, const ViewModel::ScenesView& view, const ScenesDemo& demo, double now_ms)
{
    // 120 BPM: a beat every 500 ms.
    const auto beats = static_cast<std::uint64_t>(std::max(0.0, now_ms) / 500.0) % 256; // bars 1-64 over and over
    auto& tr = state.transport;
    tr.playing = true;
    tr.tempo_bpm = 120.0;
    tr.grid_tempo_bpm = 120.0f;
    tr.beats_per_bar = 4;
    tr.bar = static_cast<std::uint32_t>(beats / 4);
    tr.beat = static_cast<std::uint32_t>(beats % 4);
    const auto sixteenths = static_cast<std::uint64_t>(std::max(0.0, now_ms) / 125.0);
    for (std::size_t t = 0; t < demo_track_count && t < max_tracks; ++t) {
        auto& tv = state.tracks[t];
        const auto& tc = view.tracks[t];
        tv.has_sound = true;
        tv.clip = tc.playing;
        tv.clip_playing = tc.playing != engine::no_clip;
        const auto* c = view.clip(tc.playing);
        tv.steps = static_cast<std::uint16_t>(c != nullptr ? c->bars * 16 : 0);
        tv.step = static_cast<std::uint16_t>(tv.steps > 0 ? sixteenths % tv.steps : 0);
        tv.launch_pending = tc.pending != engine::no_clip;
        tv.pending_clip = tc.pending;
        tv.stop_pending = view.launch.pending != engine::no_scene && tc.playing != engine::no_clip && tc.pending == engine::no_clip;
        tv.recording = demo.cells && t == 0 && tc.playing != engine::no_clip;
        tv.rec_armed = false;
        tv.out_peak = {0.2f, 0.2f};
    }
    auto& s = state.scene;
    s = SceneView{};
    if (view.launch.playing != engine::no_scene) {
        const auto* p = view.find(view.launch.playing);
        s.playing = view.launch.playing;
        s.bars = static_cast<std::uint16_t>(p != nullptr ? p->length_bars : 1);
        s.repeats = static_cast<std::uint8_t>(p != nullptr ? p->contents.repeat : 1);
        const auto total = static_cast<std::uint64_t>(s.bars) * s.repeats;
        const auto counted = demo.follow ? total - 1 : (beats / 4 + 2) % std::max<std::uint64_t>(1, total - 1);
        s.bar = static_cast<std::uint16_t>(counted % s.bars);
        s.pass = static_cast<std::uint8_t>(counted / s.bars);
        const auto i = view.index_of(s.playing);
        s.then = static_cast<std::uint8_t>(p != nullptr ? p->contents.then : engine::SceneThen::loop);
        s.then_scene = i + 1 < view.scenes.size() ? view.scenes[i + 1].id : 0;
        s.source = static_cast<std::uint8_t>(engine::SceneLaunchSource::hand);
    }
    if (view.launch.pending != engine::no_scene) {
        s.launch_pending = true;
        s.pending = view.launch.pending;
    }
}

} // namespace pun::ui
