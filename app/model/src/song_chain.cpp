// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/song_chain.hpp>

#include <pun/ui/scenes_view.hpp>
#include <pun/ui/top_bar.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace pun::ui {

namespace {

const char* const dot = " \xc2\xb7 ";  // " · "
const char* const times = "\xc3\x97"; // "×"

using Next = engine::ChainPositionEvent::Next;

std::optional<std::size_t> index_of_id(const ViewModel::ChainView& chain, engine::ChainStepId id) noexcept
{
    if (id == engine::no_chain_step) {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < chain.steps.size(); ++i) {
        if (chain.steps[i].step.id == id) {
            return i;
        }
    }
    return std::nullopt;
}

std::uint32_t scene_bars_of(const ViewModel::ScenesView& scenes, engine::SceneId scene) noexcept
{
    const auto* s = scenes.find(scene);
    return s != nullptr ? s->length_bars : 0;
}

std::string titled(const ViewModel::ChainView& chain, const ViewModel::ScenesView& scenes, std::size_t index)
{
    return chain_step_number(index) + " " + chain_step_name(chain, scenes, index);
}

int digits(std::uint32_t n) noexcept
{
    int d = 1;
    while (n >= 10) {
        n /= 10;
        ++d;
    }
    return d;
}

std::string padded(std::uint32_t n, int width)
{
    std::string s = std::to_string(n);
    if (static_cast<int>(s.size()) < width) {
        s.insert(0, static_cast<std::size_t>(width) - s.size(), '0');
    }
    return s;
}

} // namespace

// ---------------------------------------------------------------------------
// What each step plays

std::optional<std::size_t> chain_playing_index(const ViewModel::ChainView& chain,
                                               const engine::ChainPositionEvent& position) noexcept
{
    if (!position.is_playing()) {
        return std::nullopt;
    }
    return index_of_id(chain, position.step_id);
}

bool chain_playing_step(const ViewModel::ChainView& chain, const engine::ChainPositionEvent& position,
                        std::size_t index) noexcept
{
    const auto p = chain_playing_index(chain, position);
    return p && *p == index;
}

std::optional<std::size_t> chain_cued_index(const ViewModel::ChainView& chain,
                                            const engine::ChainPositionEvent& position) noexcept
{
    if (!position.is_playing() || !position.is_cued()) {
        return std::nullopt;
    }
    const auto kind = position.next_kind();
    if ((kind != Next::step && kind != Next::loop) || position.next >= chain.steps.size()) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(position.next);
}

std::optional<std::size_t> chain_next_index(const ViewModel::ChainView& chain,
                                            const engine::ChainPositionEvent& position) noexcept
{
    if (!position.is_playing() || position.is_cued() || position.step_id == engine::no_chain_step) {
        return std::nullopt;
    }
    const auto kind = position.next_kind();
    if (kind == Next::loop && !chain.steps.empty()) {
        return std::size_t{0};
    }
    if (kind != Next::step || position.next >= chain.steps.size()) {
        return std::nullopt;
    }
    return static_cast<std::size_t>(position.next);
}

std::vector<std::uint32_t> chain_spans(const ViewModel::ChainView& chain, const engine::ChainPositionEvent& position)
{
    std::vector<std::uint32_t> spans(chain.steps.size());
    for (std::size_t i = 0; i < spans.size(); ++i) {
        const auto& s = chain.steps[i];
        spans[i] = s.bars * std::max<std::uint32_t>(1, s.step.repeat);
    }
    if (const auto p = chain_playing_index(chain, position); p && position.bars > 0) {
        spans[*p] = static_cast<std::uint32_t>(position.bars) * std::max<std::uint32_t>(1, position.repeats);
    }
    return spans;
}

std::uint32_t chain_total_bars(std::span<const std::uint32_t> spans, const engine::ChainPositionEvent& position) noexcept
{
    if (position.is_playing() && position.total > 0) {
        return position.total;
    }
    std::uint32_t total = 0;
    for (const auto s : spans) {
        total += s;
    }
    return total;
}

std::uint32_t chain_elapsed_bars(const engine::ChainPositionEvent& position) noexcept
{
    return position.is_playing() ? position.elapsed : 0;
}

bool chain_step_overridden(const ViewModel::ChainStepRow& row, std::uint32_t scene_bars) noexcept
{
    return row.step.repeat != 1 || (!row.step.scene_length() && row.step.length != scene_bars);
}

// ---------------------------------------------------------------------------
// Texts

std::string chain_step_number(std::size_t index)
{
    return padded(static_cast<std::uint32_t>(index + 1), 2);
}

std::string chain_step_name(const ViewModel::ChainView& chain, const ViewModel::ScenesView& scenes, std::size_t index)
{
    if (index >= chain.steps.size()) {
        return {};
    }
    const auto scene = chain.steps[index].step.scene;
    const auto at = scenes.index_of(scene);
    if (at >= scenes.scenes.size()) {
        return "GONE";
    }
    const auto& name = scenes.scenes[at].contents.name;
    return name.empty() ? "SCENE " + scene_number(at) : name;
}

std::string chain_step_meta(std::uint32_t bars, std::uint32_t repeat)
{
    auto s = bars_text(bars);
    if (repeat > 1) {
        s += std::string(" ") + times + " " + std::to_string(repeat);
    }
    return s;
}

std::string clock_text(double seconds)
{
    const auto total = static_cast<long long>(std::floor(std::max(0.0, seconds)));
    char buf[32];
    std::snprintf(buf, sizeof buf, "%lld:%02lld", total / 60, total % 60);
    return buf;
}

ChainTimeText chain_time_text(std::uint32_t elapsed, std::uint32_t total, const engine::SongTimeline& timeline,
                              std::uint32_t beats_per_bar)
{
    const auto clock = [&](std::uint32_t bars) {
        return clock_text(timeline.seconds_at(static_cast<double>(bars) * std::max<std::uint32_t>(1, beats_per_bar)));
    };
    const int width = digits(std::max(elapsed, total));
    ChainTimeText t;
    t.bars = "BARS " + padded(elapsed, width) + " / " + padded(total, width);
    t.clock = clock(elapsed) + " / " + clock(total);
    return t;
}

ChainNowNext chain_now_next(const ViewModel::ChainView& chain, const ViewModel::ScenesView& scenes,
                            const engine::ChainPositionEvent& position)
{
    ChainNowNext n;
    if (chain.empty()) {
        n.now = chain::empty_hint;
        n.empty = true;
        return n;
    }
    if (!position.is_playing()) {
        const auto count = chain.steps.size();
        n.now = std::string("CHAIN") + dot + std::to_string(count) + (count == 1 ? " STEP" : " STEPS");
        n.next = std::string("FROM") + dot + titled(chain, scenes, 0);
        n.glyph = ChainNextGlyph::step;
        return n;
    }
    const auto playing = chain_playing_index(chain, position);
    n.held = position.is_held();
    if (playing) {
        n.now = std::string(n.held ? "HELD" : "NOW") + dot + titled(chain, scenes, *playing);
    } else {
        n.now = "STARTS ON THE BAR LINE";
    }
    const char* head = position.is_cued() ? "CUED" : (n.held ? "ON RESUME" : "NEXT");
    switch (position.next_kind()) {
    case Next::step:
        if (position.next < chain.steps.size()) {
            n.next = std::string(head) + dot + titled(chain, scenes, position.next);
            if (const auto* scene = scenes.find(chain.steps[position.next].step.scene); scene != nullptr && scene->contents.has_tempo()) {
                n.next += dot + scene_tempo_mark(scene->contents); // the jump coming (issue #340)
            }
            n.glyph = ChainNextGlyph::step;
        }
        break;
    case Next::end:
        n.next = std::string(head) + dot + "END";
        n.glyph = ChainNextGlyph::end;
        break;
    case Next::loop:
        n.next = std::string(head) + dot + "LOOP";
        n.glyph = ChainNextGlyph::loop;
        break;
    case Next::none: break;
    }
    return n;
}

// ---------------------------------------------------------------------------
// Layout

ChainLineLayout layout_chain_line(int width, int y, bool held) noexcept
{
    using namespace chain;
    ChainLineLayout l;
    l.play = Rect{0, y, play_w, line_h};
    int right = width;
    l.height = Rect{right - height_w, y, height_w, line_h};
    right = l.height.x - gap;
    l.loop = Rect{right - loop_w, y, loop_w, line_h};
    right = l.loop.x - gap;
    l.export_ = Rect{right - export_w, y, export_w, line_h}; // EXPORT (issue #160)
    right = l.export_.x - gap;
    l.step = Rect{right - step_w, y, step_w, line_h}; // + STEP / ▶ FROM SEL (issue #147)
    right = l.step.x - gap;
    if (held) {
        l.resume = Rect{right - resume_w, y, resume_w, line_h};
        right = l.resume.x - gap;
    }
    l.time = Rect{right - time_w, y, time_w, line_h};
    right = l.time.x - gap;
    const int left = l.play.right() + gap;
    const int avail = std::max(0, right - left);
    const int now_w = std::min(avail, std::clamp(avail * 2 / 5, now_min_w, now_max_w));
    const int map_w = avail - now_w - gap;
    if (map_w < map_min_w) {
        l.now = Rect{left, y, avail, line_h};
    } else {
        l.now = Rect{left, y, now_w, line_h};
        l.map = Rect{l.now.right() + gap, y, map_w, line_h};
    }
    return l;
}

ChainLayout layout_chain(int width, BottomHeight height, bool held) noexcept
{
    ChainLayout l;
    l.width = width;
    l.height = height;
    if (height == BottomHeight::folded) {
        l.line = layout_chain_line(width, (static_cast<int>(height) - chain::line_h) / 2, held);
        return l;
    }
    l.line = layout_chain_line(width, chain::pad, held);
    // At 400 the tiles keep 220's height: the edit strip and the picker go
    // under them (layout_chain_edit, layout_chain_picker).
    const int top = chain::pad + chain::line_h + chain::pad;
    l.strip = Rect{0, top, width, static_cast<int>(BottomHeight::normal) - top - chain::pad};
    return l;
}

std::vector<ChainSpan> layout_chain_tiles(std::span<const std::uint32_t> spans)
{
    std::vector<ChainSpan> tiles(spans.size());
    int x = 0;
    for (std::size_t i = 0; i < spans.size(); ++i) {
        const auto px = static_cast<long long>(spans[i]) * chain::bar_px;
        const int w = static_cast<int>(std::clamp<long long>(px, chain::tile_min_w, 1 << 24));
        tiles[i] = ChainSpan{x, w};
        x += w + chain::tile_gap;
    }
    return tiles;
}

int chain_content_width(std::span<const ChainSpan> tiles) noexcept
{
    return tiles.empty() ? 0 : tiles.back().right();
}

ChainSpan chain_bar_cell(const ChainSpan& tile, std::uint32_t cells, std::uint32_t index) noexcept
{
    if (cells == 0) {
        return {};
    }
    const auto edge = [&](std::uint32_t i) {
        return tile.x + static_cast<int>(static_cast<long long>(tile.w) * i / cells);
    };
    const int x = edge(index);
    const int w = std::max(1, edge(index + 1) - x - 2);
    return ChainSpan{x, w};
}

std::optional<std::size_t> chain_tile_at(std::span<const ChainSpan> tiles, int x) noexcept
{
    const auto it = std::upper_bound(tiles.begin(), tiles.end(), x, [](int v, const ChainSpan& t) { return v < t.x; });
    if (it == tiles.begin()) {
        return std::nullopt;
    }
    const auto i = static_cast<std::size_t>(std::distance(tiles.begin(), it) - 1);
    return x < tiles[i].right() ? std::optional<std::size_t>(i) : std::nullopt;
}

std::vector<ChainSpan> layout_chain_map(std::span<const std::uint32_t> spans, int width)
{
    std::vector<ChainSpan> blocks(spans.size());
    if (spans.empty() || width <= 0) {
        return blocks;
    }
    std::uint64_t total = 0;
    for (const auto s : spans) {
        total += s;
    }
    const bool even = total == 0; // every scene gone: equal blocks
    if (even) {
        total = spans.size();
    }
    const int gap = width / static_cast<int>(spans.size()) >= 6 ? 1 : 0;
    std::uint64_t start = 0;
    for (std::size_t i = 0; i < spans.size(); ++i) {
        const std::uint64_t len = even ? 1 : spans[i];
        const int x = static_cast<int>(static_cast<std::uint64_t>(width) * start / total);
        const int next = static_cast<int>(static_cast<std::uint64_t>(width) * (start + len) / total);
        blocks[i] = ChainSpan{x, std::max(1, next - x - gap)};
        start += len;
    }
    return blocks;
}

int chain_map_playhead(std::uint32_t elapsed, std::uint32_t total, int width) noexcept
{
    if (total == 0 || width <= 0) {
        return 0;
    }
    return static_cast<int>(static_cast<long long>(width) * std::min(elapsed, total) / total);
}

std::optional<std::size_t> chain_map_step_at(std::span<const ChainSpan> blocks, int x) noexcept
{
    std::optional<std::size_t> best;
    int best_d = 0;
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        const auto& b = blocks[i];
        const int d = x < b.x ? b.x - x : (x >= b.right() ? x - b.right() + 1 : 0);
        if (!best || d < best_d) {
            best = i;
            best_d = d;
        }
        if (d == 0) {
            break;
        }
    }
    return best;
}

int clamp_chain_scroll(int offset, int content, int viewport) noexcept
{
    return std::clamp(offset, 0, std::max(0, content - viewport));
}

int follow_chain_scroll(int offset, const ChainSpan& tile, std::optional<ChainSpan> focus, int content,
                        int viewport) noexcept
{
    const int m = std::min(chain::follow_margin, viewport / 4);
    ChainSpan target = tile;
    if (tile.w > viewport - 2 * m) {
        target = focus ? *focus : ChainSpan{tile.x, 0};
    }
    int o = offset;
    if (target.x < o + m || target.right() > o + viewport - m) {
        // Out of view: it goes a quarter in from the left, so the steps after
        // it show too (and it stays put for a while).
        const int lead = std::max(m, std::min(viewport / 4, viewport - m - target.w));
        o = target.x - lead;
    }
    return clamp_chain_scroll(o, content, viewport);
}

// ---------------------------------------------------------------------------
// Looks

ChainTileLook chain_tile_look(const ViewModel::ChainView& chain, const ViewModel::ScenesView& scenes,
                              const engine::ChainPositionEvent& position, std::size_t index)
{
    ChainTileLook l;
    if (index >= chain.steps.size()) {
        return l;
    }
    const auto& row = chain.steps[index];
    l.number = chain_step_number(index);
    l.name = chain_step_name(chain, scenes, index);
    l.diamond = chain_step_overridden(row, scene_bars_of(scenes, row.step.scene));
    if (const auto* scene = scenes.find(row.step.scene); scene != nullptr && scene->contents.has_tempo()) {
        l.tempo = scene_tempo_mark(scene->contents); // issue #340
        l.tempo_short = tempo_text(scene->contents.tempo_bpm);
    }
    std::uint32_t bars = row.bars;
    std::uint32_t repeat = std::max<std::uint32_t>(1, row.step.repeat);
    if (chain_playing_step(chain, position, index)) {
        if (position.bars > 0) {
            bars = position.bars;
            repeat = std::max<std::uint32_t>(1, position.repeats);
        }
        l.state = ChainTileState::playing;
        l.held = position.is_held();
        l.cells = bars * repeat;
        l.bar = static_cast<int>(std::min(position.bar_in_step(), l.cells > 0 ? l.cells - 1 : 0));
        if (l.held) {
            l.status = "HELD";
        } else {
            l.status = "BAR " + std::to_string(position.bar + 1) + "/" + std::to_string(bars);
            if (repeat > 1) {
                l.status += dot + std::to_string(position.pass + 1) + "/" + std::to_string(repeat);
            }
            // The next bar within the step: the next bar of this pass, or
            // the next pass's first (past the last, the chain moves on).
            const bool next_pass = position.bar + 1u >= bars;
            if (!next_pass || position.pass + 1u < repeat) {
                const auto bar = next_pass ? 0u : position.bar + 1u;
                l.status_next = "BAR " + std::to_string(bar + 1u) + "/" + std::to_string(bars);
                if (repeat > 1) {
                    l.status_next += dot + std::to_string(position.pass + (next_pass ? 2u : 1u)) + "/" + std::to_string(repeat);
                }
            }
        }
    } else if (const auto c = chain_cued_index(chain, position); c && *c == index) {
        l.state = ChainTileState::cued;
        l.status = std::string("CUED") + dot + "NEXT BAR";
    } else if (const auto n = chain_next_index(chain, position); n && *n == index) {
        l.state = ChainTileState::next;
        l.status = position.is_held() ? "ON RESUME" : "NEXT";
    }
    l.meta = chain_step_meta(bars, repeat);
    return l;
}

ChainHeadLook chain_head_look(const ViewModel::ChainView& chain, const engine::ChainPositionEvent& position) noexcept
{
    ChainHeadLook h;
    h.playing = position.is_playing();
    h.empty = chain.empty();
    h.held = position.is_playing() && position.is_held();
    h.loop = chain.loop;
    return h;
}

bool ChainFollow::update(const engine::ChainPositionEvent& position) noexcept
{
    if (position.step_id != step_id_) {
        step_id_ = position.step_id;
        held_ = false;
        return true;
    }
    return !held_;
}

// ---------------------------------------------------------------------------
// MIDI learn and the mapping (issue #149)

std::string_view chain_action_name(ChainAction action) noexcept
{
    switch (action) {
    case ChainAction::play: return "chain_play";
    case ChainAction::stop: return "chain_stop";
    case ChainAction::resume: return "chain_resume";
    case ChainAction::loop: return "chain_loop";
    case ChainAction::next: return "chain_next";
    case ChainAction::previous: return "chain_previous";
    case ChainAction::play_from_sel: return "chain_play_from_sel";
    case ChainAction::export_panel: return "chain_export";
    case ChainAction::render: return "chain_render";
    }
    return {};
}

std::optional<ChainAction> parse_chain_action(std::string_view name) noexcept
{
    for (std::size_t i = 0; i < chain_action_count; ++i) {
        const auto a = static_cast<ChainAction>(i);
        if (name == chain_action_name(a)) {
            return a;
        }
    }
    return std::nullopt;
}

std::vector<ChainLearnHit> chain_learn_hits(const ChainLayout& layout, bool editing)
{
    std::vector<ChainLearnHit> hits;
    // Room for all 8 at once; without it GCC 13 at -O3 warns falsely
    // (-Wstringop-overflow) in the growth push_back inlines.
    hits.reserve(8);
    const auto add = [&](const Rect& r, ChainAction a) {
        if (!r.empty()) {
            hits.push_back({r, a});
        }
    };
    const auto halves = [&](const Rect& r, ChainAction left, ChainAction right) {
        const int lw = r.w / 2;
        add(Rect{r.x, r.y, lw, r.h}, left);
        add(Rect{r.x + lw, r.y, r.w - lw, r.h}, right);
    };
    const auto& l = layout.line;
    halves(l.play, ChainAction::play, ChainAction::stop);
    halves(l.now, ChainAction::previous, ChainAction::next);
    add(l.resume, ChainAction::resume);
    if (editing) {
        add(l.step, ChainAction::play_from_sel);
    }
    add(l.export_, ChainAction::export_panel); // issue #160 (RENDER is the panel's)
    add(l.loop, ChainAction::loop);
    return hits;
}

ChainPerformed perform_chain_action(ViewModel& model, ChainAction action, bool pressed,
                                    std::optional<std::size_t> selected)
{
    if (!pressed) {
        return ChainPerformed::ignored;
    }
    const auto head = chain_head_look(model.chain(), model.state().chain);
    bool ok = false;
    switch (action) {
    case ChainAction::play:
        if (head.playing) {
            ok = model.stop(); // ■: the transport's STOP stops the chain
        } else if (head.empty) {
            return ChainPerformed::empty;
        } else {
            ok = model.play_chain(0);
        }
        break;
    case ChainAction::stop: ok = model.stop(); break;
    case ChainAction::resume: ok = model.chain_resume(); break;
    case ChainAction::loop: ok = model.set_chain_loop(!head.loop); break;
    case ChainAction::next: ok = model.chain_next(); break;
    case ChainAction::previous: ok = model.chain_previous(); break;
    case ChainAction::play_from_sel:
        if (!selected || *selected >= model.chain().steps.size()) {
            return ChainPerformed::no_selection;
        }
        ok = model.play_chain(*selected);
        break;
    case ChainAction::export_panel:
    case ChainAction::render: return ChainPerformed::app; // the app opens the panel, renders
    }
    return ok ? ChainPerformed::done : ChainPerformed::ignored;
}

// ---------------------------------------------------------------------------
// Editing at 400 (issue #147)

ChainEditLayout layout_chain_edit(int width) noexcept
{
    using namespace chain;
    ChainEditLayout l;
    const int y = edit_y;
    l.hint = Rect{0, y, width, line_h};
    // The fixed parts and 12 gaps; the scene 160..300; the info the rest.
    constexpr int fixed = 2 * move_w + 6 * step_button_w + len_w + default_w + repeat_w + dup_w + delete_w + 12 * gap;
    const int scene_w = std::clamp(width - fixed, scene_min_w, scene_max_w);
    int x = 0;
    const auto put = [&](Rect& r, int w) {
        r = Rect{x, y, w, line_h};
        x += w + gap;
    };
    put(l.move_left, move_w);
    put(l.move_right, move_w);
    put(l.scene, scene_w);
    put(l.len_minus, step_button_w);
    put(l.len, len_w);
    put(l.len_plus, step_button_w);
    put(l.len_default, default_w);
    put(l.rep_minus, step_button_w);
    put(l.rep, repeat_w);
    put(l.rep_plus, step_button_w);
    put(l.dup, dup_w);
    put(l.del, delete_w);
    if (width - x >= info_min_w) {
        l.info = Rect{x, y, width - x, line_h};
    }
    return l;
}

ChainPickerLayout layout_chain_picker(int width, std::size_t scenes, std::size_t page)
{
    using namespace chain;
    ChainPickerLayout l;
    const int y1 = picker_y;
    const int y2 = picker_y + line_h + picker_line_gap;
    l.label = Rect{0, y1, pick_label_w, line_h};
    const int left = pick_label_w + gap;
    const int per_line = std::max(1, (width - left + gap) / (pick_tile_w + gap));
    l.per_page = static_cast<std::size_t>(per_line) * 2;
    l.pages = scenes == 0 ? 1 : (scenes + l.per_page - 1) / l.per_page;
    l.page = std::min(page, l.pages - 1);
    if (l.pages > 1) {
        l.prev = Rect{0, y2, pick_page_w, line_h};
        l.next = Rect{pick_label_w - pick_page_w, y2, pick_page_w, line_h};
    }
    l.first = l.page * l.per_page;
    const std::size_t count = std::min(l.per_page, scenes - std::min(scenes, l.first));
    l.tiles.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const int line = static_cast<int>(i) / per_line;
        const int col = static_cast<int>(i) % per_line;
        l.tiles.push_back(Rect{left + col * (pick_tile_w + gap), line == 0 ? y1 : y2, pick_tile_w, line_h});
    }
    return l;
}

void ChainSelection::tap(const ViewModel::ChainView& chain, std::size_t index) noexcept
{
    const auto now = this->index(chain);
    if (now && *now == index) {
        clear();
    } else {
        select(chain, index);
    }
}

void ChainSelection::select(const ViewModel::ChainView& chain, std::optional<std::size_t> index) noexcept
{
    if (!index || *index >= chain.steps.size()) {
        clear();
        return;
    }
    id_ = chain.steps[*index].step.id;
    index_ = *index;
}

void ChainSelection::follow(const ViewModel::ChainView& chain) noexcept
{
    if (id_ == engine::no_chain_step) {
        return;
    }
    if (const auto i = index_of_id(chain, id_)) {
        index_ = *i;
        return;
    }
    if (chain.steps.empty()) {
        clear();
        return;
    }
    select(chain, std::min(index_, chain.steps.size() - 1));
}

std::optional<std::size_t> ChainSelection::index(const ViewModel::ChainView& chain) const noexcept
{
    if (id_ == engine::no_chain_step) {
        return std::nullopt;
    }
    if (index_ < chain.steps.size() && chain.steps[index_].step.id == id_) {
        return index_;
    }
    return index_of_id(chain, id_);
}

ChainPickerLabel chain_picker_label(ChainPickerMode mode, std::optional<std::size_t> selected)
{
    if (mode == ChainPickerMode::scene && selected) {
        return {"SCENE OF", "STEP " + chain_step_number(*selected)};
    }
    return {"+ SCENE", selected ? "AFTER " + chain_step_number(*selected) : std::string("AT END")};
}

std::size_t chain_insert_at(const ViewModel::ChainView& chain, std::optional<std::size_t> selected) noexcept
{
    return selected && *selected < chain.steps.size() ? *selected + 1 : chain.steps.size();
}

std::uint32_t chain_length_after(const ViewModel::ChainStepRow& row, int delta) noexcept
{
    const long long now = row.step.scene_length() ? std::max<std::uint32_t>(1, row.bars) : row.step.length;
    return static_cast<std::uint32_t>(
        std::clamp<long long>(now + delta, 1, static_cast<long long>(engine::ChainStep::max_length)));
}

std::uint32_t chain_repeat_after(const ViewModel::ChainStepRow& row, int delta) noexcept
{
    return static_cast<std::uint32_t>(std::clamp<long long>(static_cast<long long>(row.step.repeat) + delta,
                                                            engine::ChainStep::repeat_min,
                                                            engine::ChainStep::repeat_max));
}

int chain_drag_steps(float travel_px, int px) noexcept
{
    if (px <= 0) {
        return 0;
    }
    return static_cast<int>(travel_px / static_cast<float>(px)); // towards zero
}

ChainEditLook chain_edit_look(const ViewModel::ChainView& chain, const ViewModel::ScenesView& scenes,
                              std::optional<std::size_t> selected)
{
    ChainEditLook l;
    if (chain.empty()) {
        l.hint = std::string("THE CHAIN IS EMPTY") + dot + "TAP A SCENE BELOW TO ADD IT";
        return l;
    }
    if (!selected || *selected >= chain.steps.size()) {
        l.hint = std::string("TAP A STEP TO EDIT IT") + dot + "A SCENE BELOW GOES AT THE END";
        return l;
    }
    const auto i = *selected;
    const auto& row = chain.steps[i];
    l.shown = true;
    l.scene = chain_step_number(i) + dot + chain_step_name(chain, scenes, i);
    const std::uint32_t bars = row.step.scene_length() ? row.bars : row.step.length;
    l.len = "LEN " + std::to_string(bars);
    l.len_default = row.step.scene_length();
    l.rep = std::string(times) + std::to_string(row.step.repeat);
    std::uint32_t before = 0;
    for (std::size_t k = 0; k < i; ++k) {
        before += chain.steps[k].bars * std::max<std::uint32_t>(1, chain.steps[k].step.repeat);
    }
    const std::uint32_t span = row.bars * std::max<std::uint32_t>(1, row.step.repeat);
    l.info = "STEP " + chain_step_number(i) + " / " + chain_step_number(chain.steps.size() - 1) + dot + "FROM BAR " +
             padded(before + 1, 3) + dot + bars_text(span);
    l.first = i == 0;
    l.last = i + 1 >= chain.steps.size();
    l.len_min = chain_length_after(row, 0) <= 1;
    l.len_max = chain_length_after(row, 0) >= engine::ChainStep::max_length;
    l.rep_min = row.step.repeat <= engine::ChainStep::repeat_min;
    l.rep_max = row.step.repeat >= engine::ChainStep::repeat_max;
    l.full = chain.steps.size() >= engine::chain_steps_max;
    return l;
}

BottomHeight chain_height_after(ChainHeightCause cause, BottomHeight now) noexcept
{
    switch (cause) {
    case ChainHeightCause::add_chain:
    case ChainHeightCause::add_step:
    case ChainHeightCause::long_press: return BottomHeight::grown;
    case ChainHeightCause::play_chain: return BottomHeight::folded;
    }
    return now;
}

std::size_t chain_uses(const ViewModel::ChainView& chain, engine::SceneId scene) noexcept
{
    std::size_t n = 0;
    for (const auto& r : chain.steps) {
        n += r.step.scene == scene ? 1 : 0;
    }
    return n;
}

std::string in_chain_text(std::size_t uses)
{
    return uses == 0 ? std::string() : std::string("IN CHAIN ") + times + std::to_string(uses);
}

// ---------------------------------------------------------------------------
// Debug

std::optional<ChainDemo> parse_chain_demo(std::string_view name)
{
    ChainDemo d;
    d.name = std::string(name);
    if (name == "playing") {
    } else if (name == "held") {
        d.held = true;
    } else if (name == "cued") {
        d.cued = true;
    } else if (name == "stopped") {
        d.playing = false;
    } else if (name == "empty") {
        d.steps = 0;
        d.playing = false;
    } else if (name == "loop") {
        d.loop = true;
    } else if (name == "scrolled") {
        d.scroll = 1600;
    } else if (name == "edit") { // issue #147: a step selected (with --bottom=400)
        d.select = 5;
    } else {
        return std::nullopt;
    }
    return d;
}

void demo_chain_setup(ViewModel& model, std::span<const engine::SceneId> scenes, const ChainDemo& demo)
{
    if (scenes.empty()) {
        return;
    }
    // A song's shape over the demo's nine scenes: INTRO, VERSE A, BUILD, DROP,
    // BREAK, VERSE B, OUTRO, FILL X, DROP 2.
    static constexpr std::size_t order[] = {0, 1, 1, 2, 7, 3, 4, 5, 2, 8, 7, 3, 4, 1, 2, 8, 6};
    for (std::size_t i = 0; i < demo.steps; ++i) {
        const auto scene = scenes[order[i % std::size(order)] % scenes.size()];
        std::uint32_t length = engine::ChainStep::default_length;
        std::uint32_t repeat = 1;
        if (i % 5 == 3) {
            repeat = 2; // ◆
        }
        if (i % 7 == 4) {
            length = 2; // ◆ (FILL X is 1 bar)
        }
        (void)model.append_chain_step(scene, length, repeat);
    }
    if (demo.loop) {
        (void)model.set_chain_loop(true);
    }
}

void demo_chain_state(ViewState& state, const ViewModel::ChainView& chain, const ChainDemo& demo, double now_ms)
{
    engine::ChainPositionEvent e{};
    if (!demo.playing || chain.empty()) {
        state.chain = e;
        return;
    }
    std::vector<std::uint32_t> spans(chain.steps.size());
    std::uint32_t total = 0;
    for (std::size_t i = 0; i < spans.size(); ++i) {
        spans[i] = std::max<std::uint32_t>(1, chain.steps[i].bars) * std::max<std::uint32_t>(1, chain.steps[i].step.repeat);
        total += spans[i];
    }
    // A bar every 2 s (120 BPM, 4/4); HELD stays where it was.
    auto bars = static_cast<std::uint32_t>(std::max(0.0, now_ms) / 2000.0);
    if (demo.held) {
        bars = 0;
    }
    const std::uint32_t start = demo.loop ? total - std::min(total, 6u) : 21; // the loop demo near the end
    std::uint32_t at = (start + bars) % total;
    std::size_t index = 0;
    std::uint32_t before = 0;
    while (index + 1 < spans.size() && at >= spans[index]) {
        at -= spans[index];
        before += spans[index];
        ++index;
    }
    const auto& row = chain.steps[index];
    const std::uint32_t pass_bars = std::max<std::uint32_t>(1, row.bars);
    e.step_id = row.step.id;
    e.step = static_cast<std::uint8_t>(std::min<std::size_t>(index, 255));
    e.bars = static_cast<std::uint16_t>(pass_bars);
    e.repeats = static_cast<std::uint8_t>(std::max<std::uint32_t>(1, row.step.repeat));
    e.bar = static_cast<std::uint8_t>(at % pass_bars);
    e.pass = static_cast<std::uint8_t>(at / pass_bars);
    e.elapsed = static_cast<std::uint16_t>(before + at);
    e.total = static_cast<std::uint16_t>(total);
    Next kind = Next::step;
    std::size_t next = index + 1;
    if (demo.cued) {
        next = (index + 3) % spans.size();
    } else if (next >= spans.size()) {
        kind = chain.loop ? Next::loop : Next::end;
        next = 0;
    }
    e.next = static_cast<std::uint8_t>(std::min<std::size_t>(next, 255));
    e.flags = static_cast<std::uint8_t>(engine::ChainPositionEvent::playing |
                                        (demo.held ? engine::ChainPositionEvent::held : 0) |
                                        (demo.cued ? engine::ChainPositionEvent::cued : 0) |
                                        (static_cast<unsigned>(kind) << engine::ChainPositionEvent::next_shift));
    state.chain = e;
}

} // namespace pun::ui
