// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/scenes_view.hpp>

#include <pun/ui/clip_bar.hpp>
#include <pun/ui/top_bar.hpp>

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
    // STOP ALL and PUT split the launch column as + SCENE and CAPTURE do.
    l.stop_all = {l.row.add.x, 0, tracks::add_w, scenes::stop_h};
    l.put = {l.row.add.x + tracks::add_w + tracks::gap, 0, tracks::side_w, scenes::stop_h};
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
    return {0, layout.grid.y + row * scenes::row_pitch, layout.row.add.right(), scenes::row_h};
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

std::string follow_text(const ViewModel::SceneRow& scene, const ViewModel::ScenesView&)
{
    return scene.contents.is_auto() ? "AUTO " + bars_text(scene.length_bars) : bars_text(scene.length_bars);
}

std::string scene_tempo_mark(const engine::SceneContents& contents)
{
    if (!contents.has_tempo()) {
        return {};
    }
    return (contents.ramp_bars > 0 ? "TO " : "") + tempo_text(contents.tempo_bpm) + " BPM";
}

std::string scene_title(const ViewModel::ScenesView& view, engine::SceneId scene)
{
    const auto i = view.index_of(scene);
    if (i >= view.scenes.size()) {
        return {};
    }
    return scene_number(i) + " " + view.scenes[i].contents.name;
}

std::vector<std::string> scene_tags(const ViewModel::ScenesView& view, const std::vector<engine::SceneSlot>& slots)
{
    std::vector<std::size_t> at;
    for (const auto& slot : slots) {
        at.push_back(view.index_of(slot.scene)); // scenes.size(): not in the store
    }
    std::sort(at.begin(), at.end());
    at.erase(std::unique(at.begin(), at.end()), at.end());
    std::vector<std::string> tags;
    for (const auto i : at) {
        tags.push_back(i < view.scenes.size() ? "SC " + scene_number(i) : std::string("SC ?"));
    }
    return tags;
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

std::optional<SceneChainNext> chain_next_scene(const ViewModel::ChainView& chain,
                                               const engine::ChainPositionEvent& position) noexcept
{
    using Next = engine::ChainPositionEvent::Next;
    if (!position.is_playing()) {
        return std::nullopt;
    }
    const auto kind = position.next_kind();
    if (kind != Next::step && kind != Next::loop) {
        return std::nullopt;
    }
    const std::size_t step = kind == Next::loop ? 0 : position.next;
    if (step >= chain.steps.size()) {
        return std::nullopt;
    }
    return SceneChainNext{chain.steps[step].step.scene, step, position.is_held()};
}

SceneRowLook scene_row_look(const ViewModel::ScenesView& view, std::size_t index, const ViewState& state, bool blink_on)
{
    static const ViewModel::ChainView none;
    return scene_row_look(view, index, state, blink_on, none, 0);
}

SceneRowLook scene_row_look(const ViewModel::ScenesView& view, std::size_t index, const ViewState& state, bool blink_on,
                            const ViewModel::ChainView& chain, std::size_t in_chain)
{
    SceneRowLook l;
    if (index >= view.scenes.size()) {
        return l;
    }
    const auto& scene = view.scenes[index];
    l.number = scene_number(index);
    l.name = cut_name(scene.contents.name, scenes::name_max_shown);
    l.follow = follow_text(scene, view);
    l.tempo = scene_tempo_mark(scene.contents);
    l.tempo_moves = scene.contents.has_tempo() && std::abs(scene.contents.tempo_bpm - state.transport.song_tempo_bpm) > 0.005;
    const auto playing = playing_scene(view, state);
    const auto& position = state.chain;
    constexpr auto from_chain = static_cast<std::uint8_t>(engine::SceneLaunchSource::chain);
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
        // The chain's cued step (a jump, ▶ CHAIN): which step it is.
        if (state.scene.pending == scene.id && state.scene.pending_source == from_chain && position.is_cued() &&
            position.next_kind() == engine::ChainPositionEvent::Next::step && position.next < chain.steps.size() &&
            chain.steps[position.next].step.scene == scene.id) {
            l.status = "WAIT" + std::string(dot) + "STEP " + std::to_string(position.next + 1u);
        }
        return l;
    }
    if (playing == scene.id) {
        l.play = ScenePlay::playing;
        l.play_text = "PLAYING";
        const auto& s = state.scene;
        // Launched by the chain: the playing step names it and the launch was
        // the chain's (a hand launch of the same scene says HAND).
        const bool by_chain = s.playing == scene.id && s.source == from_chain && position.is_playing() &&
                              position.step_id != engine::no_chain_step && position.step < chain.steps.size() &&
                              chain.steps[position.step].step.scene == scene.id;
        if (by_chain) {
            const std::string who = "STEP " + std::to_string(position.step + 1u);
            const std::uint32_t total = static_cast<std::uint32_t>(position.bars) * std::max<std::uint8_t>(1, position.repeats);
            if (total > 0) {
                const auto bar = std::min(position.bar_in_step(), total - 1u);
                l.status = who + dot + "BAR " + std::to_string(bar + 1u) + "/" + std::to_string(total);
                if (bar + 1u < total) { // past the step's last bar the chain moves on
                    l.status_next = who + dot + "BAR " + std::to_string(bar + 2u) + "/" + std::to_string(total);
                }
                l.progress = std::clamp((static_cast<float>(bar) + 1.0f) / static_cast<float>(total), 0.0f, 1.0f);
            } else {
                l.status = who;
            }
            return l;
        }
        const std::string who = "HAND";
        if (s.playing == scene.id && s.bars > 0) {
            l.status = who + dot + "BAR " + std::to_string(s.bar + 1u) + "/" + std::to_string(s.bars);
            l.status_next = who + dot + "BAR " + std::to_string((s.bar + 1u) % s.bars + 1u) + "/" + std::to_string(s.bars);
            l.progress = std::clamp((static_cast<float>(s.bar) + 1.0f) / static_cast<float>(s.bars), 0.0f, 1.0f);
        } else {
            l.status = who;
        }
        return l;
    }
    if (const auto next = chain_next_scene(chain, position); next && next->scene == scene.id) {
        l.play = ScenePlay::next;
        l.play_text = "NEXT";
        l.status_dashed = true; // steady: nobody pressed it
        l.status_dim = next->on_resume;
        l.status = next->on_resume ? std::string("NEXT ON RESUME") : std::string("CHAIN NEXT");
        return l;
    }
    if (in_chain > 0) {
        l.status = std::string("IN CHAIN ") + times + std::to_string(in_chain);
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
        } else {
            // ADR 0362: the newest scene's empty cells and the one under the
            // pointer invite a pick (a tap opens the clip list).
            l.invite = scene_index + 1 == view.scenes.size() ||
                       (context.hover_scene == scene_index && context.hover_track == track);
            l.name = l.invite ? "+ CLIP" : "+";
        }
        return l;
    }
    l.kind = SceneCellKind::clip;
    l.name = cut_name(clip->name, scenes::name_max_shown);
    const std::string length = length_text(clip->beats, clip->beats_per_bar); // "1 1/3 BARS" in 3/4 (ADR 0323)
    l.meta = length;
    l.show_steps = true;
    l.steps = clip->first_bar;
    l.step_count = clip->first_bar_steps;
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
            // The bar of the meter the step is in (ADR 0323): its beat over the bar's.
            const auto step = static_cast<std::uint32_t>(tv.step) % steps_total;
            const auto bars = std::max<std::uint32_t>(1, clip->bars);
            const auto bar = static_cast<std::uint32_t>(
                static_cast<std::uint64_t>(step) * clip->beats /
                (static_cast<std::uint64_t>(steps_total) * std::max<std::uint32_t>(1, clip->beats_per_bar)));
            l.meta = std::to_string(std::min(bar, bars - 1) + 1) + "/" + std::to_string(bars) + dot + length;
            l.meta_next = std::to_string((std::min(bar, bars - 1) + 1) % bars + 1) + "/" + std::to_string(bars) + dot + length;
            l.playhead = static_cast<float>(step + 1) / static_cast<float>(steps_total);
        } else {
            l.meta = std::string("1/") + std::to_string(clip->bars) + dot + length;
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
                     std::optional<std::size_t> pending, std::optional<std::size_t> next, bool next_on_resume)
{
    ScenePins pins;
    const auto first = scroll.offset();
    const auto end = first + static_cast<std::size_t>(std::max(1, rows));
    const auto consider = [&](std::optional<std::size_t> index, ScenePinKind kind, bool on_resume) {
        if (!index) {
            return;
        }
        if (*index < first) {
            if (!pins.top) {
                pins.top = ScenePin{*index, kind, on_resume};
            }
        } else if (*index >= end) {
            if (!pins.bottom) {
                pins.bottom = ScenePin{*index, kind, on_resume};
            }
        }
    };
    consider(playing, ScenePinKind::playing, false);
    consider(pending, ScenePinKind::pending, false);
    if (next != playing && next != pending) { // its row says PLAYING or WAIT
        consider(next, ScenePinKind::next, next_on_resume);
    }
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
    case ScenePinKind::next: return title + dot + (pin.on_resume ? "ON RESUME" : "CHAIN NEXT");
    }
    return title;
}

// ---------------------------------------------------------------------------
// Scene edits

engine::SceneContents with_length(engine::SceneContents contents, std::uint32_t length_now, int delta,
                                  std::uint32_t beats_per_bar)
{
    // Whole bars of the set's meter (ADR 0323: the scene stores beats; a part
    // bar counts as a whole one, as the scene plays it).
    const std::uint32_t bar = beats_per_bar == 0 ? engine::clip_beats_per_bar : beats_per_bar;
    const long long most = engine::SceneContents::max_beats / bar;
    const auto from = static_cast<long long>(contents.is_auto() ? std::max<std::uint32_t>(1, length_now)
                                                                : engine::bars_holding(contents.beats, bar));
    contents.beats = bar * static_cast<std::uint32_t>(std::clamp<long long>(from + delta, 1, most));
    return contents;
}

engine::SceneContents with_auto(engine::SceneContents contents, std::uint32_t length_now, std::uint32_t beats_per_bar)
{
    const std::uint32_t bar = beats_per_bar == 0 ? engine::clip_beats_per_bar : beats_per_bar;
    contents.beats = contents.is_auto()
                         ? bar * std::clamp<std::uint32_t>(length_now, 1, engine::SceneContents::max_beats / bar)
                         : engine::SceneContents::auto_beats;
    return contents;
}

engine::SceneContents with_next_quantize(engine::SceneContents contents)
{
    contents.quantize = next_quantize(contents.quantize);
    return contents;
}

engine::SceneContents with_tempo(engine::SceneContents contents, double bpm)
{
    contents.tempo_bpm = clamp_tempo(bpm);
    return contents;
}

engine::SceneContents without_tempo(engine::SceneContents contents)
{
    contents.tempo_bpm = engine::SceneContents::no_tempo; // RAMP is kept (ADR 0394)
    return contents;
}

engine::SceneContents with_tempo_step(engine::SceneContents contents, double now_bpm, int direction, bool fine)
{
    contents.tempo_bpm = nudge_tempo(contents.has_tempo() ? contents.tempo_bpm : now_bpm, direction, fine);
    return contents;
}

engine::SceneContents with_ramp_step(engine::SceneContents contents, int delta)
{
    contents.ramp_bars = static_cast<std::uint32_t>(
        std::clamp(static_cast<int>(std::min(contents.ramp_bars, engine::SceneContents::max_ramp_bars)) + delta, 0,
                   static_cast<int>(engine::SceneContents::max_ramp_bars)));
    return contents;
}

engine::SceneContents with_next_ramp(engine::SceneContents contents)
{
    std::uint32_t next = 0; // after the longest: OFF
    for (std::uint32_t bars = engine::SceneContents::max_ramp_bars; bars > contents.ramp_bars; bars /= 2) {
        next = bars;
    }
    contents.ramp_bars = next;
    return contents;
}

SceneTempoLook scene_tempo_look(const engine::SceneContents& contents)
{
    SceneTempoLook l;
    l.on = contents.has_tempo();
    l.tempo = "TEMPO " + (l.on ? tempo_text(contents.tempo_bpm) : std::string("OFF"));
    l.ramp = "RAMP " + (contents.ramp_bars > 0 ? bars_text(contents.ramp_bars) : std::string("OFF"));
    l.ramp_min = contents.ramp_bars == 0;
    l.ramp_max = contents.ramp_bars >= engine::SceneContents::max_ramp_bars;
    return l;
}

std::string scene_tempo_change(const engine::SceneContents& before, const engine::SceneContents& after)
{
    const auto l = scene_tempo_look(after);
    std::string s = before.tempo_bpm != after.tempo_bpm ? l.tempo : std::string();
    if (before.ramp_bars != after.ramp_bars) {
        s += (s.empty() ? "" : dot) + l.ramp;
    }
    return s;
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
    // Line 1: the name 100..240 (132 at 1280's 960 px), the length, TEMPO and
    // RAMP (issue #340), 12 px more between the three.
    constexpr int group = 12;
    constexpr int length_w = 44 + 72 + 44 + 64 + 4 * 4;
    constexpr int tempo_w = 44 + 108 + 44 + 88 + 52 + 5 * 4;
    constexpr int ramp_w = 44 + 108 + 44 + 2 * 4;
    const int name_w = std::clamp(width - 4 - length_w - tempo_w - ramp_w - 2 * group, 100, 240);
    int x = lay({{&l.name, name_w}, {&l.len_minus, 44}, {&l.len, 72}, {&l.len_plus, 44}, {&l.auto_len, 64}}, 0, 0, h);
    x = lay({{&l.tempo_minus, 44}, {&l.tempo, 108}, {&l.tempo_plus, 44}, {&l.tempo_now, 88}, {&l.tempo_off, 52}},
            x + group, 0, h);
    lay({{&l.ramp_minus, 44}, {&l.ramp, 108}, {&l.ramp_plus, 44}}, x + group, 0, h);
    lay({{&l.quantize, 72}, {&l.chain, 96}, {&l.dup, 64}, {&l.move_up, 64}, {&l.move_down, 64}, {&l.undo, 64}, {&l.redo, 64}, {&l.del, 88},
         {&l.in_chain, 136}},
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
    // Issue #329: CHANGE CLIP first (a cell's width), REMOVE with its word
    // (two 66 px halves once armed). 852 px and 6 gaps: 876 (the row is
    // 960 at 1280).
    lay({{&l.change, 152}, {&l.put, 152}, {&l.share, 112}, {&l.quantize, 96}, {&l.copy, 72}, {&l.paste, 136},
         {&l.remove, 132}},
        0, y2, h);
    return l;
}

CellStripLook cell_strip_look(const ViewModel::ScenesView& view, engine::SceneId scene, std::size_t track)
{
    CellStripLook l;
    const auto* s = view.find(scene);
    const auto* c = s != nullptr ? view.clip(slot_of(*s, track)) : nullptr;
    l.full = c != nullptr;
    l.clip = l.full ? slot_of(*s, track) : engine::no_clip;
    l.change = l.full ? "CHANGE CLIP" : "PICK CLIP";
    l.remove_available = l.full;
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
    text += dot + c->name + dot + length_text(c->beats, c->beats_per_bar);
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
    case SceneActionKind::tempo_down: return "scene_tempo_down";
    case SceneActionKind::tempo_up: return "scene_tempo_up";
    case SceneActionKind::tempo_now: return "scene_tempo_now";
    case SceneActionKind::tempo_off: return "scene_tempo_off";
    case SceneActionKind::ramp_down: return "scene_ramp_down";
    case SceneActionKind::ramp_up: return "scene_ramp_up";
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
    for (const auto kind : {SceneActionKind::tempo_down, SceneActionKind::tempo_up, SceneActionKind::tempo_now,
                            SceneActionKind::tempo_off, SceneActionKind::ramp_down, SceneActionKind::ramp_up}) {
        if (name == scene_action_name({kind})) {
            return SceneAction{kind}; // issue #340
        }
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
    } else if (name == "cellstripempty") {
        d.playing = 1;
        d.cell_strip_scene = 3;
        d.cell_strip_track = 4; // DROP's T05: empty
    } else if (name == "pick") {
        d.playing = 3;
        d.new_scene = true;
        d.pick_scene = 9; // the new one
        d.pick_track = 1;
    } else if (name == "pickedge") {
        d.playing = 3;
        d.new_scene = true;
        d.pick_scene = 6; // OUTRO: T04, T06 and T08 empty
        d.pick_track = -1;
        d.pick_cursor = 2;
    } else if (name == "hear" || name == "hearmain") { // issue #330
        d.playing = 3;
        d.new_scene = true;
        d.pick_scene = 9;
        d.pick_track = 1;
        d.pick_cursor = 2;
        d.pick_hear = true;
        d.hear_on_cue = name == "hear";
    } else if (name == "tempo") { // issue #340
        d.tempo = true;
        d.playing = 2; // BUILD
        d.ramp_to = 140.0;
    } else if (name == "tempodown") {
        d.tempo = true;
        d.playing = 4; // BREAK
        d.tempo_now = 140.0;
        d.ramp_to = 96.0;
    } else if (name == "temposcene" || name == "tempostripoff") {
        d.tempo = true;
        d.playing = 3; // DROP
        d.tempo_now = 140.0;
        d.strip_scene = name == "tempostripoff" ? 1 : -1; // VERSE A
    } else if (name == "tempostrip") {
        d.tempo = true;
        d.playing = 3;
        d.tempo_now = 140.0;
        d.strip_scene = 4; // BREAK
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
    std::array<int, 8> slots; // clip variant per track (-1: empty)
};

const std::array<DemoScene, 9> demo_scene_list{{
    {"INTRO", 4, {-1, -1, 0, 0, -1, -1, -1, -1}},
    {"VERSE A", 8, {0, 0, 0, 0, 0, 0, -1, -1}},
    {"BUILD", 4, {0, 0, 2, 0, 2, 1, -1, 0}},
    {"DROP", 8, {0, 2, 0, 0, -1, 0, 0, 0}},
    {"BREAK", 4, {-1, 1, 1, 1, 1, -1, -1, -1}},
    {"VERSE B", 0, {0, 1, 0, 1, 1, 0, 0, 1}},
    {"OUTRO", 4, {1, -1, 1, -1, 1, -1, 1, -1}},
    {"FILL X", 1, {2, -1, 2, -1, -1, 1, 2, -1}},
    {"DROP 2", 8, {0, 2, 0, 2, -1, 2, 0, 2}},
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
            c.beats = d.bars * engine::clip_beats_per_bar;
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
        c.beats = s.bars * engine::clip_beats_per_bar;
        c.slots.assign(max_tracks, engine::no_clip);
        for (std::size_t t = 0; t < 8; ++t) {
            if (s.slots[t] >= 0) {
                c.slots[t] = ids[t][static_cast<std::size_t>(s.slots[t])];
            }
        }
        if (demo.tempo) { // issue #340: the song's tempos
            const std::size_t at = setup.scenes.size();
            c.tempo_bpm = at == 2 || at == 3 ? 140.0 : at == 4 ? 96.0 : at == 5 ? 120.0 : at == 8 ? 142.5 : 0.0;
            c.ramp_bars = at == 2 ? 4 : at == 4 ? 2 : 0;
        }
        setup.scenes.push_back(model.create_scene(std::move(c)));
    }
    if (demo.new_scene) {
        engine::SceneContents c; // just added: empty
        c.name = "SCENE " + scene_number(setup.scenes.size());
        c.beats = 4 * engine::clip_beats_per_bar;
        c.slots.assign(max_tracks, engine::no_clip);
        setup.scenes.push_back(model.create_scene(std::move(c)));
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
    tr.tempo_bpm = demo.tempo_now;
    tr.song_tempo_bpm = demo.tempo_now;
    if (demo.ramp_to > 0.0) { // issue #340: beat by beat over 16 beats, over and over
        tr.tempo_bpm += (demo.ramp_to - demo.tempo_now) * static_cast<double>(beats % 16) / 16.0;
        tr.song_tempo_bpm = demo.ramp_to;
    }
    tr.own_tempo_bpm = 120.0;
    tr.grid_tempo_bpm = static_cast<float>(tr.tempo_bpm);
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
        s.bar = static_cast<std::uint16_t>((beats / 4 + 2) % std::max<std::uint16_t>(1, s.bars));
        s.source = static_cast<std::uint8_t>(engine::SceneLaunchSource::hand);
    }
    if (view.launch.pending != engine::no_scene) {
        s.launch_pending = true;
        s.pending = view.launch.pending;
    }
}

} // namespace pun::ui
