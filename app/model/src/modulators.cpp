// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/modulators.hpp>

#include <pun/engine/mod_params.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/master_limiter.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/track_compressor.hpp>
#include <pun/ui/note_name.hpp>
#include <pun/ui/scenes_view.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>

namespace pun::ui {

namespace {

using engine::ModType;
using engine::ModulatorSettings;

constexpr std::string_view dot = " \xc2\xb7 ";
constexpr std::string_view prefix = "mod_";

template <typename E>
constexpr std::size_t at(E e) noexcept
{
    return static_cast<std::size_t>(e);
}

template <typename E>
float get(const ModulatorSettings& s, E e) noexcept
{
    return s.values[at(e)];
}

template <typename E>
int choice(const ModulatorSettings& s, E e) noexcept
{
    return static_cast<int>(std::lround(s.values[at(e)]));
}

template <typename E>
void put(ModulatorSettings& s, E e, float v) noexcept
{
    s.values[at(e)] = v;
}

std::string join(std::initializer_list<std::string> parts)
{
    std::string out;
    for (const auto& p : parts) {
        if (p.empty()) {
            continue;
        }
        if (!out.empty()) {
            out += dot;
        }
        out += p;
    }
    return out;
}

std::string ms_text(float ms)
{
    char b[32];
    if (ms >= 1000.0f) {
        std::snprintf(b, sizeof b, "%.1f S", static_cast<double>(ms) / 1000.0);
    } else {
        std::snprintf(b, sizeof b, "%d MS", static_cast<int>(std::lround(ms)));
    }
    return b;
}

// RANDOM's and STEP's grid divisions (0140, 0141).
constexpr std::array<std::string_view, 5> grid_names{"1/16", "1/8", "1/4", "1/2", "1 BAR"};
constexpr std::array<std::string_view, 9> lfo_divisions{"1/32", "1/16", "1/8",    "1/4",   "1/2",
                                                        "1 BAR", "2 BARS", "4 BARS", "8 BARS"};

std::string_view pick(std::span<const std::string_view> names, int i)
{
    return names[static_cast<std::size_t>(std::clamp(i, 0, static_cast<int>(names.size()) - 1))];
}

// A synced length with its feel (LfoFeel): "1/8T", "1 BAR D".
std::string with_feel(std::string r, int feel)
{
    if (feel == static_cast<int>(engine::LfoFeel::triplet)) {
        r += r.find(' ') != std::string::npos ? " T" : "T";
    } else if (feel == static_cast<int>(engine::LfoFeel::dotted)) {
        r += r.find(' ') != std::string::npos ? " D" : "D";
    }
    return r;
}

} // namespace

// ---------------------------------------------------------------------------
// Texts

std::string_view mod_type_name(ModType type) noexcept
{
    switch (type) {
    case ModType::none: return "";
    case ModType::lfo: return "LFO";
    case ModType::env: return "ENV";
    case ModType::note: return "NOTE";
    case ModType::random: return "RANDOM";
    case ModType::step: return "STEP";
    case ModType::macro: return "MACRO";
    case ModType::scene: return "SCENE";
    }
    return "";
}

std::string mod_slot_name(std::size_t modulator)
{
    return "M" + std::to_string(modulator + 1);
}

std::string mod_track_text(float note_track)
{
    const auto t = static_cast<std::uint32_t>(std::lround(std::max(0.0f, note_track)));
    if (t == engine::mod_note_track_selected) {
        return "SEL";
    }
    char b[16];
    std::snprintf(b, sizeof b, "T%02u", t + 1);
    return b;
}

std::string lfo_rate_text(const ModulatorSettings& s)
{
    using engine::LfoSetting;
    char b[32];
    if (choice(s, LfoSetting::rate_mode) == static_cast<int>(engine::LfoRateMode::free)) {
        const float hz = get(s, LfoSetting::free_hz);
        std::snprintf(b, sizeof b, hz < 10.0f ? "%.2f HZ" : "%.1f HZ", static_cast<double>(hz));
        return b;
    }
    return with_feel(std::string(pick(lfo_divisions, choice(s, LfoSetting::division))), choice(s, LfoSetting::feel));
}

std::string step_length_text(const ModulatorSettings& s)
{
    using engine::StepSetting;
    return with_feel(std::string(pick(grid_names, choice(s, StepSetting::length))), choice(s, StepSetting::feel));
}

std::string modulator_summary(const ModulatorSettings& s)
{
    switch (s.type) {
    case ModType::none: return {};
    case ModType::lfo: {
        using engine::LfoSetting;
        static constexpr std::array<std::string_view, 5> shapes{"SINE", "TRI", "SAW", "SQR", "S&H"};
        const int retrig = choice(s, LfoSetting::retrigger);
        std::string r;
        if (retrig == static_cast<int>(engine::LfoRetrigger::note)) {
            r = "NOTE " + mod_track_text(get(s, LfoSetting::note_track));
        } else if (retrig == static_cast<int>(engine::LfoRetrigger::scene)) {
            r = "SCENE";
        }
        return join({std::string(pick(shapes, choice(s, LfoSetting::shape))), lfo_rate_text(s), r});
    }
    case ModType::env: {
        using engine::EnvSetting;
        const bool ad = choice(s, EnvSetting::mode) == static_cast<int>(engine::EnvMode::ad);
        std::string trig;
        if (choice(s, EnvSetting::trigger) == static_cast<int>(engine::EnvTrigger::grid)) {
            static constexpr std::array<std::string_view, 3> grids{"1/4", "1/2", "1 BAR"};
            trig = "GRID " + std::string(pick(grids, choice(s, EnvSetting::grid_division)));
        } else {
            trig = "NOTE " + mod_track_text(get(s, EnvSetting::note_track));
        }
        return join({ad ? "AD" : "ADSR", trig});
    }
    case ModType::note: {
        using engine::NoteSetting;
        static constexpr std::array<std::string_view, 4> sources{"VEL", "PITCH", "NOTE #", "AT"};
        const int src = choice(s, NoteSetting::source);
        const bool at_src = src == static_cast<int>(engine::NoteSource::aftertouch);
        const bool fall = choice(s, NoteSetting::release) == static_cast<int>(engine::NoteRelease::fall);
        return join({std::string(pick(sources, src)), mod_track_text(get(s, NoteSetting::note_track)),
                     at_src ? std::string() : std::string(fall ? "FALL" : "HOLD")});
    }
    case ModType::random: {
        using engine::RandomSetting;
        const bool note = choice(s, RandomSetting::trigger) == static_cast<int>(engine::RandomTrigger::note);
        const std::string when = note ? "NOTE " + mod_track_text(get(s, RandomSetting::note_track))
                                      : std::string(pick(grid_names, choice(s, RandomSetting::division)));
        return join({when, "SEED " + std::to_string(choice(s, RandomSetting::seed))});
    }
    case ModType::step: {
        using engine::StepSetting;
        const auto count = engine::step_count_of_stored(static_cast<std::size_t>(std::max(0, choice(s, StepSetting::count))));
        const bool scene = choice(s, StepSetting::retrigger) == static_cast<int>(engine::StepRetrigger::scene);
        return join({std::to_string(count) + " STEPS", step_length_text(s),
                     scene ? "SCENE" : ""});
    }
    case ModType::macro: {
        using engine::MacroSetting;
        // Issue #441: "62%", "M2 x INV M3", "INV M5", "62% MIN M4".
        const std::string knob = std::to_string(static_cast<int>(std::lround(get(s, MacroSetting::value) * 100.0f))) + "%";
        const auto input = [&](int v, bool inv) { // v: B's numbering (0 NONE, 1 KNOB, 2.. M1..)
            return (inv ? "INV " : "") + (v <= 1 ? knob : mod_slot_name(static_cast<std::size_t>(v - 2)));
        };
        static constexpr std::array<std::string_view, engine::macro_op_count> ops{"+", "-", "x", "/", "MIN", "MAX"};
        std::string what = input(choice(s, MacroSetting::a) + 1, choice(s, MacroSetting::a_inv) != 0);
        if (const int b = choice(s, MacroSetting::b); b > 0) {
            what += " " + std::string(pick(ops, choice(s, MacroSetting::op))) + " " +
                    input(b, choice(s, MacroSetting::b_inv) != 0);
        }
        return join({what, ms_text(get(s, MacroSetting::smoothing_ms))});
    }
    case ModType::scene: {
        using engine::SceneModSetting;
        return join({"DEFAULT " + std::to_string(static_cast<int>(std::lround(get(s, SceneModSetting::default_value) * 100.0f))) + "%",
                     ms_text(get(s, SceneModSetting::smooth_ms))});
    }
    }
    return {};
}

std::string mod_tile_line(const ViewModel& model, std::size_t modulator)
{
    if (modulator >= engine::modulator_count) {
        return {};
    }
    const auto& v = model.modulators();
    const auto& s = v.settings[modulator];
    if (s.type != ModType::scene) {
        return modulator_summary(s);
    }
    const auto pos = current_scene_position(model);
    const std::string now = pos ? scene_bar_name(model, *pos) : std::string("NO SCENE");
    return join({now, std::to_string(static_cast<int>(std::lround(std::clamp(v.output[modulator], 0.0f, 1.0f) * 100.0f))) + "%"});
}

bool mod_gate_on(const ModulatorSettings& s) noexcept
{
    return s.type != ModType::none && get(s, engine::GateSetting::on) != 0.0f;
}

std::optional<ModGateLines> mod_gate_lines(const ModulatorSettings& s) noexcept
{
    if (!mod_gate_on(s)) {
        return std::nullopt;
    }
    const float low = get(s, engine::GateSetting::low);
    return ModGateLines{low, std::max(low, get(s, engine::GateSetting::high))};
}

float mod_gated(const ModulatorSettings& s, float v) noexcept
{
    if (!mod_gate_on(s)) {
        return v;
    }
    switch (engine::gate_zone(v, get(s, engine::GateSetting::low), get(s, engine::GateSetting::high))) {
    case engine::GateZone::low: return get(s, engine::GateSetting::low_to);
    case engine::GateZone::high: return get(s, engine::GateSetting::high_to);
    case engine::GateZone::pass: break;
    }
    return v;
}

std::string mod_targets_text(std::size_t targets)
{
    return targets == 0 ? std::string("-") : std::to_string(targets);
}

std::size_t mod_typed_count(const ViewModel::ModulatorsView& view) noexcept
{
    return static_cast<std::size_t>(std::count_if(view.settings.begin(), view.settings.end(),
                                                  [](const ModulatorSettings& s) { return s.type != ModType::none; }));
}

std::string mod_bank_text(const ViewModel::ModulatorsView& view)
{
    return std::to_string(mod_typed_count(view)) + " OF 16";
}

ModulatorSettings new_modulator_settings()
{
    return engine::default_modulator_settings(ModType::lfo); // SINE, 1 BAR, FREE
}

std::vector<TracePoint> trace_points(const ModTrace& trace, int w, int h)
{
    std::vector<TracePoint> out;
    const std::size_t n = trace.size();
    if (n == 0 || w <= 0 || h <= 0) {
        return out;
    }
    out.reserve(n);
    constexpr auto cap = ModTrace::capacity;
    for (std::size_t i = 0; i < n; ++i) {
        const auto k = static_cast<int>(cap - n + i);
        const int x = k * (w - 1) / static_cast<int>(cap - 1);
        const int y = (h - 1) - static_cast<int>(std::lround(std::clamp(trace.at(i), 0.0f, 1.0f) * static_cast<float>(h - 1)));
        out.push_back({x, y});
    }
    return out;
}

int output_bar_fill(float output, int h) noexcept
{
    if (h <= 0 || output != output) {
        return 0;
    }
    return static_cast<int>(std::lround(std::clamp(output, 0.0f, 1.0f) * static_cast<float>(h)));
}

// ---------------------------------------------------------------------------
// Layout

ModulatorsLayout layout_modulators(int width, BottomHeight height, std::size_t page)
{
    using namespace mods;
    ModulatorsLayout L;
    L.height = height;
    const int h = static_cast<int>(height);
    if (height == BottomHeight::folded) {
        L.mini = true;
        L.first = 0;
        L.shown = engine::modulator_count;
        L.height_tile = {width - pad - height_w, pad, height_w, h - 2 * pad};
        const int avail = L.height_tile.x - col_gap - pad;
        const int n = static_cast<int>(engine::modulator_count);
        const int w = std::clamp((avail - (n - 1) * gap) / n, 1, tile_w);
        for (int i = 0; i < n; ++i) {
            L.tile[static_cast<std::size_t>(i)] = {pad + i * (w + gap), pad, w, h - 2 * pad};
        }
        return L;
    }
    const bool grown = height == BottomHeight::grown;
    const int inner = h - 2 * pad;
    // The column: the bank's count on top, PAGE (220), HEIGHT at the bottom.
    L.height_tile = {pad, h - pad - zone, col_w, zone};
    if (grown) {
        L.info = {pad, pad, col_w, L.height_tile.y - gap - pad};
    } else {
        L.page = {pad, L.height_tile.y - gap - 64, col_w, 64};
        L.info = {pad, pad, col_w, L.page.y - gap - pad};
    }
    const int rows = grown ? 4 : 2;
    const int th = grown ? tile_h_grown : tile_h;
    const int x0 = pad + col_w + col_gap;
    const int y0 = pad + (inner - (rows * th + (rows - 1) * gap)) / 2;
    L.first = grown ? 0 : std::min(page, pages - 1) * page_size;
    L.shown = grown ? engine::modulator_count : page_size;
    for (std::size_t i = 0; i < L.shown; ++i) {
        const int c = static_cast<int>(i % 4);
        const int r = static_cast<int>(i / 4);
        L.tile[L.first + i] = {x0 + c * (tile_w + gap), y0 + r * (th + gap), tile_w, th};
    }
    const int ex = x0 + 4 * tile_w + 3 * gap + col_gap;
    if (width - pad - ex >= editor_min) {
        L.editor = {ex, pad, width - pad - ex, inner};
        L.ed = layout_mod_editor(L.editor, height);
    }
    return L;
}

ModEditorLayout layout_mod_editor(const Rect& E, BottomHeight height, int columns)
{
    using namespace mods;
    ModEditorLayout L;
    L.area = E;
    const int cols = std::clamp(columns, 1, ctl_cols_max);
    L.columns = cols;
    if (E.empty() || height == BottomHeight::folded) {
        return L;
    }
    // The header: the number, the type squares, the settings line, CLEAR.
    L.name = {E.x, E.y, ed_name_w, ed_head_h};
    L.clear = {E.right() - ed_clear_w, E.y, ed_clear_w, ed_head_h};
    const int n_types = static_cast<int>(mod_editor_types.size());
    const int type_room = E.w - ed_name_w - ed_clear_w - 2 * ed_gap - (n_types - 1) * ed_type_gap;
    const int tw = std::clamp(type_room / n_types, ed_type_min, ed_type_max);
    for (int i = 0; i < n_types; ++i) {
        L.types[static_cast<std::size_t>(i)] = {L.name.right() + ed_gap + i * (tw + ed_type_gap), E.y, tw, ed_head_h};
    }
    const int sx = L.types.back().right() + ed_gap;
    // GATE (issue #299) left of CLEAR; no room (1280): CLEAR's right half,
    // free while CLEAR shows its bin.
    const bool gate_fits = L.clear.x - ed_gap - sx >= ed_gate_w;
    L.gate = gate_fits ? Rect{L.clear.x - ed_gap - ed_gate_w, E.y, ed_gate_w, ed_head_h}
                       : Rect{L.clear.x + ed_clear_w / 2, E.y, ed_clear_w / 2, ed_head_h};
    const int send = (gate_fits ? L.gate.x : L.clear.x) - ed_gap;
    if (send - sx >= ed_summary_min) {
        L.summary = {sx, E.y, send - sx, ed_head_h};
    }
    // The body: the scope, then the controls (4 columns; ENV 5).
    const int by = E.y + ed_head_h + ed_gap;
    const int bh = E.bottom() - by;
    if (bh <= 0) {
        return L;
    }
    const int ch = std::min(controls_h, bh);
    int cw = ctl_w;
    if (E.w - ed_gap - scope_min_w - (cols - 1) * ctl_gap < cols * ctl_w) {
        cw = std::max(ctl_min_w, (E.w - ed_gap - scope_min_w - (cols - 1) * ctl_gap) / cols);
    }
    const int block_w = cols * cw + (cols - 1) * ctl_gap;
    const int sw = std::clamp(E.w - ed_gap - block_w, 0, scope_max_w);
    L.scope = {E.x, by, sw, ch};
    L.controls = {L.scope.right() + ed_gap, by, block_w, ch};
    const int knob_y = L.controls.y + choice_h + ctl_gap;
    for (int i = 0; i < cols; ++i) {
        const int x = L.controls.x + i * (cw + ctl_gap);
        L.choice[static_cast<std::size_t>(i)] = {x, L.controls.y, cw, choice_h};
        L.knob[static_cast<std::size_t>(i)] = {x, knob_y, cw, L.controls.bottom() - knob_y};
    }
    // The target list's place (#124).
    const int tx = L.controls.right() + ed_gap;
    if (E.right() - tx >= targets_min_w) {
        L.targets = {tx, by, E.right() - tx, bh};
        if (height == BottomHeight::grown) {
            L.scope.h = bh; // the scope takes the height beside the controls
        }
    } else if (height == BottomHeight::grown && bh - ch - ed_gap > 0) {
        L.targets = {E.x, by + ch + ed_gap, E.w, bh - ch - ed_gap};
    }
    if (L.targets.empty()) {
        L.targets_swap = {E.x, by, E.w, bh}; // 1280 x 220 (issue #124): the TARGETS toggle swaps the body for the list
    }
    return L;
}

ModEditorLayout layout_mod_editor(const Rect& E, BottomHeight height, ModType type)
{
    using namespace mods;
    if (type != ModType::step && type != ModType::scene) {
        return layout_mod_editor(E, height, mod_type_columns(type));
    }
    // The header as for every type; the body: [scope] controls grid [targets].
    // SCENE (issue #259): one wider column, a wider grid.
    const bool scene = type == ModType::scene;
    const int cols = scene ? scene_cols : step_cols;
    const int grid_min = scene ? scene_grid_min_w : step_grid_min_w;
    const int grid_max = scene ? scene_grid_max_w : step_grid_max_w;
    ModEditorLayout L = layout_mod_editor(E, height, cols);
    if (E.empty() || height == BottomHeight::folded) {
        return L;
    }
    const int by = E.y + ed_head_h + ed_gap;
    const int bh = E.bottom() - by;
    if (bh <= 0) {
        return L;
    }
    const int ch = std::min(controls_h, bh);
    const bool grown = height == BottomHeight::grown;
    int cw = scene ? scene_ctl_w : ctl_w;
    int block_w = cols * cw + (cols - 1) * ctl_gap;
    const int rest = E.w - block_w - ed_gap; // the grid, and the scope and the list where they fit
    L.targets = {};
    L.scope = {};
    int x = E.x;
    int grid_w = 0;
    bool beside = false; // the list beside the grid
    if (rest >= scope_min_w + ed_gap + grid_min + ed_gap + targets_min_w) {
        // Wide (1920): the grid at most 16 x 32 px, the scope and the list share the rest.
        grid_w = std::clamp(rest - 2 * ed_gap - 2 * targets_min_w, grid_min, grid_max);
        const int left = rest - grid_w - 2 * ed_gap;
        // The list keeps 280 px (issue #124: its rows' slider beside BI, SEL
        // and the bin); the scope takes the rest (120 px at 1920).
        const int sw = std::clamp(left - targets_step_w, scope_min_w, scope_max_w);
        L.scope = {E.x, by, sw, grown ? bh : ch};
        x = L.scope.right() + ed_gap;
        beside = true;
    } else {
        // Narrow (1280): no scope; the columns narrow so the grid keeps 20 px steps.
        if (rest < grid_min) {
            cw = std::max(scene ? ctl_w : step_ctl_min_w, (E.w - ed_gap - grid_min - (cols - 1) * ctl_gap) / cols);
            block_w = cols * cw + (cols - 1) * ctl_gap;
        }
        grid_w = std::min(E.w - block_w - ed_gap, grid_max);
    }
    L.controls = {x, by, block_w, ch};
    const int knob_y = L.controls.y + choice_h + ctl_gap;
    for (int i = 0; i < ctl_cols_max; ++i) {
        L.choice[static_cast<std::size_t>(i)] = {};
        L.knob[static_cast<std::size_t>(i)] = {};
    }
    for (int i = 0; i < cols; ++i) {
        const int cx = L.controls.x + i * (cw + ctl_gap);
        L.choice[static_cast<std::size_t>(i)] = {cx, L.controls.y, cw, choice_h};
        L.knob[static_cast<std::size_t>(i)] = {cx, knob_y, cw, L.controls.bottom() - knob_y};
    }
    L.grid = {L.controls.right() + ed_gap, by, std::max(0, grid_w), beside && grown ? bh : ch};
    if (beside) {
        const int tx = L.grid.right() + ed_gap;
        L.targets = {tx, by, E.right() - tx, bh};
    } else if (grown && bh - ch - ed_gap > 0) {
        L.targets = {E.x, by + ch + ed_gap, E.w, bh - ch - ed_gap};
    }
    L.targets_swap = L.targets.empty() ? Rect{E.x, by, E.w, bh} : Rect{};
    return L;
}

ModEditorLayout layout_mod_gate_page(const Rect& E, BottomHeight height)
{
    return layout_mod_editor(E, height, mods::ctl_cols_max);
}

std::size_t step_count_of(const ModulatorSettings& s) noexcept
{
    using engine::StepSetting;
    return engine::step_count_of_stored(static_cast<std::size_t>(std::max(0, choice(s, StepSetting::count))));
}

StepGridLayout layout_step_grid(const Rect& grid, std::size_t count)
{
    using namespace mods;
    StepGridLayout G;
    G.count = std::min(count, engine::step_max_count);
    G.label = {grid.x, grid.y, grid.w, std::min(step_label_h, grid.h)};
    G.bars = {grid.x, G.label.bottom(), grid.w, std::max(0, grid.h - G.label.h - step_tick_h)};
    if (G.count == 0 || G.bars.w <= 0 || G.bars.h <= 0) {
        G.count = 0;
        return G;
    }
    // Step i spans [i (w + gap) / n, (i + 1)(w + gap) / n - gap): equal widths
    // within a pixel, the last ending at the right edge.
    const int n = static_cast<int>(G.count);
    const int span = G.bars.w + step_gap;
    for (int i = 0; i < n; ++i) {
        const int x0 = G.bars.x + i * span / n;
        const int x1 = G.bars.x + (i + 1) * span / n - step_gap;
        G.step[static_cast<std::size_t>(i)] = {x0, G.bars.y, std::max(1, x1 - x0), G.bars.h};
    }
    return G;
}

int step_at(const StepGridLayout& G, int x) noexcept
{
    if (G.count == 0) {
        return -1;
    }
    const int n = static_cast<int>(G.count);
    const int span = G.bars.w + mods::step_gap;
    const int i = (x - G.bars.x) * n / span;
    return std::clamp(x < G.bars.x ? 0 : i, 0, n - 1);
}

float step_value_at(const StepGridLayout& G, int y) noexcept
{
    if (G.bars.h <= 1) {
        return 0.0f;
    }
    const float v = static_cast<float>(G.bars.bottom() - 1 - y) / static_cast<float>(G.bars.h - 1);
    return std::round(std::clamp(v, 0.0f, 1.0f) * 100.0f) / 100.0f;
}

int step_bar_fill(float value, int h) noexcept
{
    return output_bar_fill(value, h);
}

bool step_on_beat(std::size_t step, std::size_t count) noexcept
{
    const std::size_t every = count >= 12 ? 4 : count >= 6 ? 2 : 1;
    return step % every == 0;
}

SceneGridLayout layout_scene_grid(const Rect& grid, std::size_t scenes)
{
    using namespace mods;
    SceneGridLayout G;
    G.label = {grid.x, grid.y, grid.w, std::min(step_label_h, grid.h)};
    const int bars_h = grid.h - G.label.h - scene_names_h;
    if (grid.w < scene_bar_min_w || bars_h <= 0) {
        return G;
    }
    G.bars = {grid.x, G.label.bottom(), grid.w, bars_h};
    G.names = {grid.x, G.bars.bottom(), grid.w, scene_names_h};
    const int span = grid.w + scene_gap;
    G.fit = std::min(static_cast<std::size_t>(span / (scene_bar_min_w + scene_gap)), scene_bars_max);
    G.count = std::min(scenes + 1, G.fit);
    const int w = std::min(scene_bar_max_w, span / static_cast<int>(G.fit) - scene_gap);
    for (std::size_t i = 0; i < G.count; ++i) {
        const int x = grid.x + static_cast<int>(i) * (w + scene_gap);
        G.bar[i] = {x, G.bars.y, w, G.bars.h};
        G.name[i] = {x, G.names.y, w, G.names.h};
    }
    return G;
}

std::size_t scene_page_size(const SceneGridLayout& G) noexcept
{
    return G.fit > 1 ? G.fit - 1 : G.fit;
}

int scene_bar_at(const SceneGridLayout& G, int x, bool clamp) noexcept
{
    if (G.count == 0) {
        return -1;
    }
    const int n = static_cast<int>(G.count);
    if (x < G.bar[0].x) {
        return clamp ? 0 : -1;
    }
    const int pitch = G.bar[0].w + mods::scene_gap;
    const int i = (x - G.bar[0].x) / pitch;
    if (i >= n) {
        return clamp ? n - 1 : -1;
    }
    return i;
}

float scene_value_at(const SceneGridLayout& G, int y) noexcept
{
    if (G.bars.h <= 1) {
        return 0.0f;
    }
    const float v = static_cast<float>(G.bars.bottom() - 1 - y) / static_cast<float>(G.bars.h - 1);
    return std::round(std::clamp(v, 0.0f, 1.0f) * 100.0f) / 100.0f;
}

ModTileZones mod_tile_zones(int w, int h, bool mini) noexcept
{
    using namespace mods;
    if (mini) {
        return {{}, {0, h - mini_asn_h, w, mini_asn_h}, {0, 0, w, h - mini_asn_h}};
    }
    return {{0, 0, zone, zone}, {w - zone, 0, zone, zone}, {0, zone, w, h - zone}};
}

ModZone mod_tile_zone(int w, int h, bool mini, int x, int y) noexcept
{
    using namespace mods;
    if (mini) {
        return y >= h - mini_asn_h ? ModZone::asn : ModZone::body;
    }
    if (y < zone && x < zone) {
        return ModZone::on;
    }
    if (y < zone && x >= w - zone) {
        return ModZone::asn;
    }
    return ModZone::body;
}

// ---------------------------------------------------------------------------
// The tab's state

void ModulatorsUi::select(std::size_t modulator) noexcept
{
    const auto m = std::min(modulator, engine::modulator_count - 1);
    if (m != selected_) {
        target_first_ = 0; // another modulator's list, from its top
    }
    selected_ = m;
    page_ = selected_ / mods::page_size;
}

void ModulatorsUi::clamp_targets(std::size_t count, std::size_t fit) noexcept
{
    const std::size_t last = count > fit ? count - fit : 0;
    target_first_ = std::min(target_first_, last);
}

void ModulatorsUi::scroll_targets(int rows, std::size_t count, std::size_t fit) noexcept
{
    const auto last = static_cast<long long>(count > fit ? count - fit : 0);
    const auto first = std::clamp(static_cast<long long>(target_first_) + rows, 0LL, last);
    target_first_ = static_cast<std::size_t>(first);
}

void ModulatorsUi::clamp_scenes(std::size_t count) noexcept
{
    const std::size_t per = std::max<std::size_t>(1, scene_per_page_);
    const std::size_t last = count > 0 ? (count - 1) / per * per : 0; // the last page's first
    scene_first_ = std::min(scene_first_ / per * per, last);
}

bool ModulatorsUi::page_scenes(int direction, std::size_t count) noexcept
{
    const std::size_t per = std::max<std::size_t>(1, scene_per_page_);
    clamp_scenes(count);
    const std::size_t before = scene_first_;
    if (direction < 0) {
        scene_first_ = scene_first_ >= per ? scene_first_ - per : 0;
    } else if (direction > 0 && scene_first_ + per < count) {
        scene_first_ += per;
    }
    return scene_first_ != before;
}

void ModulatorsUi::follow_scene(engine::SceneId current, std::optional<std::size_t> position, std::size_t count) noexcept
{
    if (current != scene_followed_) {
        scene_followed_ = current;
        const std::size_t per = std::max<std::size_t>(1, scene_per_page_);
        if (position && (*position < scene_first_ || *position >= scene_first_ + per)) {
            scene_first_ = *position / per * per;
        }
    }
    clamp_scenes(count);
}

std::size_t ModulatorsUi::scenes_shown(std::size_t count) const noexcept
{
    return scene_first_ < count ? std::min(count - scene_first_, scene_per_page_) : 0;
}

void ModulatorsUi::page_targets(std::size_t count, std::size_t fit) noexcept
{
    if (fit == 0 || count <= fit) {
        target_first_ = 0;
        return;
    }
    const std::size_t last = count - fit;
    target_first_ = target_first_ >= last ? 0 : std::min(target_first_ + fit, last);
}

namespace {

// A type with a Track setting starts on the selected track, fixed (T01..T16,
// not SEL; ADR 0411). Only when the type is given: later selection changes
// and loaded sets leave it alone.
ModulatorSettings on_selected_track(ModulatorSettings s, std::size_t selected) noexcept
{
    std::size_t setting = 0;
    switch (s.type) {
    case ModType::lfo: setting = static_cast<std::size_t>(engine::LfoSetting::note_track); break;
    case ModType::env: setting = static_cast<std::size_t>(engine::EnvSetting::note_track); break;
    case ModType::note: setting = static_cast<std::size_t>(engine::NoteSetting::note_track); break;
    case ModType::random: setting = static_cast<std::size_t>(engine::RandomSetting::note_track); break;
    default: return s;
    }
    s.values[setting] = static_cast<float>(selected < max_tracks ? selected : 0);
    return s;
}

} // namespace

bool tap_modulator(ViewModel& model, ModulatorsUi& ui, std::size_t modulator, ModZone zone)
{
    if (modulator >= engine::modulator_count) {
        return false;
    }
    ui.select(modulator);
    const auto& s = model.modulators().settings[modulator];
    if (s.type == ModType::none) {
        // + M3: an LFO (#121 picks the type), its Track on the selected track (ADR 0411)
        return model.set_modulator(modulator, on_selected_track(new_modulator_settings(), model.mod_selected_track()));
    }
    if (zone == ModZone::on) {
        return model.set_modulator_on(modulator, !s.on);
    }
    return false; // ASN (#125) and the body select
}

// ---------------------------------------------------------------------------
// The editor's controls

namespace {

using engine::EnvSetting;
using engine::GateSetting;
using engine::LfoSetting;
using engine::MacroSetting;
using engine::NoteSetting;
using engine::RandomSetting;
using engine::StepSetting;

constexpr std::array<ModCtl, 4> lfo_choices{ModCtl::lfo_shape, ModCtl::lfo_rate_mode, ModCtl::lfo_feel,
                                            ModCtl::lfo_retrigger};
constexpr std::array<ModCtl, 3> lfo_knobs{ModCtl::lfo_rate, ModCtl::lfo_phase, ModCtl::lfo_track};
constexpr std::array<ModCtl, 1> random_choices{ModCtl::random_trigger};
constexpr std::array<ModCtl, 4> random_knobs{ModCtl::random_division, ModCtl::random_seed, ModCtl::random_smoothing,
                                             ModCtl::random_track};
constexpr std::array<ModCtl, 4> macro_knobs{ModCtl::macro_value, ModCtl::macro_smoothing, ModCtl::macro_a,
                                            ModCtl::macro_b};
// Issue #441 (ADR 0464): A, its INV, Op, B, its INV on top; Value, Smooth below.
constexpr std::array<ModCtl, 3> macro_choices{ModCtl::macro_a_inv, ModCtl::macro_op, ModCtl::macro_b_inv};
constexpr std::array<ModCtl, 5> macro_top{ModCtl::macro_a, ModCtl::macro_a_inv, ModCtl::macro_op, ModCtl::macro_b,
                                          ModCtl::macro_b_inv};
constexpr std::array<ModCtl, 2> macro_bottom{ModCtl::macro_value, ModCtl::macro_smoothing};
constexpr std::array<ModCtl, 3> env_choices{ModCtl::env_mode, ModCtl::env_trigger, ModCtl::env_every};
constexpr std::array<ModCtl, 6> env_knobs{ModCtl::env_track,   ModCtl::env_attack,  ModCtl::env_decay,
                                          ModCtl::env_sustain, ModCtl::env_release, ModCtl::env_velocity};
constexpr std::array<ModCtl, 4> env_top{ModCtl::env_mode, ModCtl::env_trigger, ModCtl::env_every, ModCtl::env_track};
constexpr std::array<ModCtl, 5> env_bottom{ModCtl::env_attack, ModCtl::env_decay, ModCtl::env_sustain,
                                           ModCtl::env_release, ModCtl::env_velocity};
constexpr std::array<ModCtl, 2> note_choices{ModCtl::note_source, ModCtl::note_release};
constexpr std::array<ModCtl, 4> note_knobs{ModCtl::note_low, ModCtl::note_high, ModCtl::note_glide,
                                           ModCtl::note_track};
constexpr std::array<ModCtl, 4> step_choices{ModCtl::step_count, ModCtl::step_length, ModCtl::step_feel,
                                             ModCtl::step_retrigger};
constexpr std::array<ModCtl, 1> step_knobs{ModCtl::step_glide};
constexpr std::array<ModCtl, 3> step_top{ModCtl::step_count, ModCtl::step_length, ModCtl::step_feel}; // #285
constexpr std::array<ModCtl, 2> step_bottom{ModCtl::step_glide, ModCtl::step_retrigger};
constexpr std::array<ModCtl, 2> scene_knobs{ModCtl::scene_default, ModCtl::scene_smooth};
constexpr std::array<ModCtl, 1> scene_bottom{ModCtl::scene_smooth}; // Default: the grid's DEFAULT bar
constexpr std::array<ModCtl, 1> gate_top{ModCtl::gate_on}; // issue #299
constexpr std::array<ModCtl, 5> gate_bottom{ModCtl::gate_low, ModCtl::gate_low_to, ModCtl::gate_high,
                                            ModCtl::gate_high_to, ModCtl::gate_smooth};

constexpr std::array<std::string_view, 5> shape_choices{"SINE", "TRI", "SAW", "SQUARE", "S&H"};
constexpr std::array<std::string_view, 2> rate_mode_choices{"SYNC", "FREE"};
constexpr std::array<std::string_view, 3> feel_choices{"STRAIGHT", "TRIPLET", "DOTTED"};
constexpr std::array<std::string_view, 3> retrigger_choices{"FREE", "NOTE", "SCENE"};
constexpr std::array<std::string_view, 2> trigger_choices{"NOTE", "GRID"};
constexpr std::array<std::string_view, 2> env_mode_choices{"ADSR", "AD"};
constexpr std::array<std::string_view, 3> env_every_choices{"1/4", "1/2", "1 BAR"};
constexpr std::array<std::string_view, 4> note_source_choices{"VELOCITY", "PITCH", "NOTE NUMBER", "AFTERTOUCH"};
constexpr std::array<std::string_view, 2> note_release_choices{"HOLD", "FALL"};
// The counts in the order offered (engine::step_counts_ascending, ADR 0324).
constexpr std::array<std::string_view, engine::step_count_choices> step_count_names{"3", "4", "6", "8", "12", "16"};

// COUNT's place in the order offered, and the stored value at a place
// (ADR 0324: the stored values of 4, 8, 16 come first, 3, 6, 12 after).
int step_count_index(const ModulatorSettings& s) noexcept
{
    const auto stored = std::clamp(choice(s, StepSetting::count), 0, static_cast<int>(engine::step_count_choices) - 1);
    return static_cast<int>(engine::step_count_rank(static_cast<engine::StepCount>(stored)));
}

float step_count_stored(int index) noexcept
{
    const auto i = std::clamp(index, 0, static_cast<int>(engine::step_count_choices) - 1);
    return static_cast<float>(engine::step_counts_ascending[static_cast<std::size_t>(i)]);
}
constexpr std::array<std::string_view, 2> step_retrigger_choices{"FREE", "SCENE"};
constexpr std::array<std::string_view, 2> gate_on_choices{"OFF", "ON"};
constexpr std::array<std::string_view, 2> macro_inv_choices{"OFF", "INV"}; // issue #441
constexpr std::array<std::string_view, engine::macro_op_count> macro_op_choices{"A+B", "A-B", "AxB", "A/B", "MIN", "MAX"};
static_assert(static_cast<int>(engine::MacroOp::mul) == 2 && static_cast<int>(engine::MacroOp::max) == 5);

bool env_grid(const ModulatorSettings& s) noexcept
{
    return choice(s, EnvSetting::trigger) == static_cast<int>(engine::EnvTrigger::grid);
}

bool env_ad(const ModulatorSettings& s) noexcept
{
    return choice(s, EnvSetting::mode) == static_cast<int>(engine::EnvMode::ad);
}

// NOTE's window in note numbers (PITCH, NOTE NUMBER) or in 0..127 values.
bool note_pitched(const ModulatorSettings& s) noexcept
{
    const int src = choice(s, NoteSetting::source);
    return src == static_cast<int>(engine::NoteSource::pitch) || src == static_cast<int>(engine::NoteSource::note_number);
}


// A note-driven source's track as a tile: T01 .. T16, then SEL.
constexpr float track_sel_step = static_cast<float>(max_tracks);

float track_step(float note_track) noexcept
{
    const auto t = static_cast<std::uint32_t>(std::lround(std::max(0.0f, note_track)));
    return t == engine::mod_note_track_selected ? track_sel_step
                                                : static_cast<float>(std::min<std::uint32_t>(t, max_tracks - 1));
}

float track_setting(float step) noexcept
{
    const int s = static_cast<int>(std::lround(step));
    return s >= static_cast<int>(max_tracks) ? static_cast<float>(engine::mod_note_track_selected)
                                             : static_cast<float>(std::max(0, s));
}

// A log setting (Hz, ms) as 0..1 of the engine's modulation scale (0145), so
// a tile, a CC and a modulator move it alike; a time of 0 is the bottom.
float to_unit(const engine::ModParamSpec& spec, float v) noexcept
{
    return v <= 0.0f ? 0.0f : engine::mod_to_unit(spec, v);
}

float from_unit(const engine::ModParamSpec& spec, float u) noexcept
{
    if (u <= 0.0f && spec.curve == engine::ModCurve::log) {
        return spec.min >= 1.0f ? 0.0f : spec.min; // a time's bottom is 0 ms; a rate's its least Hz
    }
    return engine::mod_from_unit(spec, std::clamp(u, 0.0f, 1.0f));
}

const engine::ModParamSpec& log_spec(ModCtl ctl) noexcept
{
    static constexpr engine::ModParamSpec none{};
    const engine::ModParamSpec* p = nullptr;
    switch (ctl) {
    case ModCtl::lfo_rate: p = engine::modulator_setting_mod_spec(ModType::lfo, at(LfoSetting::free_hz)); break;
    case ModCtl::random_smoothing:
        p = engine::modulator_setting_mod_spec(ModType::random, at(RandomSetting::smoothing_ms));
        break;
    case ModCtl::macro_smoothing:
        p = engine::modulator_setting_mod_spec(ModType::macro, at(MacroSetting::smoothing_ms));
        break;
    case ModCtl::env_attack: p = engine::modulator_setting_mod_spec(ModType::env, at(EnvSetting::attack_ms)); break;
    case ModCtl::env_decay: p = engine::modulator_setting_mod_spec(ModType::env, at(EnvSetting::decay_ms)); break;
    case ModCtl::env_release: p = engine::modulator_setting_mod_spec(ModType::env, at(EnvSetting::release_ms)); break;
    case ModCtl::note_glide: p = engine::modulator_setting_mod_spec(ModType::note, at(NoteSetting::glide_ms)); break;
    case ModCtl::step_glide: p = engine::modulator_setting_mod_spec(ModType::step, at(StepSetting::glide_ms)); break;
    case ModCtl::scene_smooth:
        p = engine::modulator_setting_mod_spec(ModType::scene, at(engine::SceneModSetting::smooth_ms));
        break;
    case ModCtl::gate_smooth: // the same for every type
        p = engine::modulator_setting_mod_spec(ModType::lfo, at(GateSetting::smooth_ms));
        break;
    default: break;
    }
    return p != nullptr ? *p : none;
}

bool lfo_free(const ModulatorSettings& s) noexcept
{
    return choice(s, LfoSetting::rate_mode) == static_cast<int>(engine::LfoRateMode::free);
}

std::string hz_text(float hz)
{
    char b[32];
    std::snprintf(b, sizeof b, hz < 10.0f ? "%.2f HZ" : "%.1f HZ", static_cast<double>(hz));
    return b;
}

} // namespace

ModType mod_ctl_type(ModCtl ctl) noexcept
{
    if (ctl <= ModCtl::lfo_track) {
        return ModType::lfo;
    }
    if (ctl <= ModCtl::random_track) {
        return ModType::random;
    }
    if (ctl <= ModCtl::macro_b_inv) {
        return ModType::macro;
    }
    if (ctl <= ModCtl::env_velocity) {
        return ModType::env;
    }
    if (ctl <= ModCtl::note_track) {
        return ModType::note;
    }
    if (ctl <= ModCtl::step_retrigger) {
        return ModType::step;
    }
    return ctl <= ModCtl::scene_smooth ? ModType::scene : ModType::none; // the GATE's: every type's
}

bool mod_ctl_is_gate(ModCtl ctl) noexcept
{
    return ctl >= ModCtl::gate_on && ctl < ModCtl::count;
}

bool mod_ctl_fits(ModCtl ctl, ModType type) noexcept
{
    return type != ModType::none && (mod_ctl_is_gate(ctl) || mod_ctl_type(ctl) == type);
}

bool mod_ctl_is_choice(ModCtl ctl) noexcept
{
    switch (ctl) {
    case ModCtl::lfo_shape:
    case ModCtl::lfo_rate_mode:
    case ModCtl::lfo_feel:
    case ModCtl::lfo_retrigger:
    case ModCtl::random_trigger:
    case ModCtl::env_mode:
    case ModCtl::env_trigger:
    case ModCtl::env_every:
    case ModCtl::note_source:
    case ModCtl::note_release:
    case ModCtl::step_count:
    case ModCtl::step_length:
    case ModCtl::step_feel:
    case ModCtl::step_retrigger:
    case ModCtl::macro_a_inv: // issue #441
    case ModCtl::macro_op:
    case ModCtl::macro_b_inv:
    case ModCtl::gate_on: return true;
    default: return false;
    }
}

std::string_view mod_ctl_key(ModCtl ctl) noexcept
{
    switch (ctl) {
    case ModCtl::lfo_shape: return "lfo_shape";
    case ModCtl::lfo_rate_mode: return "lfo_rate_mode";
    case ModCtl::lfo_feel: return "lfo_feel";
    case ModCtl::lfo_retrigger: return "lfo_retrigger";
    case ModCtl::lfo_rate: return "lfo_rate";
    case ModCtl::lfo_phase: return "lfo_phase";
    case ModCtl::lfo_track: return "lfo_track";
    case ModCtl::random_trigger: return "random_trigger";
    case ModCtl::random_division: return "random_division";
    case ModCtl::random_seed: return "random_seed";
    case ModCtl::random_smoothing: return "random_smoothing";
    case ModCtl::random_track: return "random_track";
    case ModCtl::macro_value: return "macro_value";
    case ModCtl::macro_smoothing: return "macro_smoothing";
    case ModCtl::macro_a: return "macro_a"; // issue #441
    case ModCtl::macro_a_inv: return "macro_a_inv";
    case ModCtl::macro_op: return "macro_op";
    case ModCtl::macro_b: return "macro_b";
    case ModCtl::macro_b_inv: return "macro_b_inv";
    case ModCtl::env_mode: return "env_mode";
    case ModCtl::env_trigger: return "env_trigger";
    case ModCtl::env_every: return "env_every";
    case ModCtl::env_track: return "env_track";
    case ModCtl::env_attack: return "env_attack";
    case ModCtl::env_decay: return "env_decay";
    case ModCtl::env_sustain: return "env_sustain";
    case ModCtl::env_release: return "env_release";
    case ModCtl::env_velocity: return "env_velocity";
    case ModCtl::note_source: return "note_source";
    case ModCtl::note_low: return "note_low";
    case ModCtl::note_high: return "note_high";
    case ModCtl::note_glide: return "note_glide";
    case ModCtl::note_release: return "note_release";
    case ModCtl::note_track: return "note_track";
    case ModCtl::step_count: return "step_count";
    case ModCtl::step_length: return "step_length";
    case ModCtl::step_feel: return "step_feel";
    case ModCtl::step_glide: return "step_glide";
    case ModCtl::step_retrigger: return "step_retrigger";
    case ModCtl::scene_default: return "scene_default";
    case ModCtl::scene_smooth: return "scene_smooth";
    case ModCtl::gate_on: return "gate_on";
    case ModCtl::gate_low: return "gate_low";
    case ModCtl::gate_low_to: return "gate_low_to";
    case ModCtl::gate_high: return "gate_high";
    case ModCtl::gate_high_to: return "gate_high_to";
    case ModCtl::gate_smooth: return "gate_smooth";
    case ModCtl::count: break;
    }
    return "";
}

std::string_view mod_ctl_label(ModCtl ctl) noexcept
{
    switch (ctl) {
    case ModCtl::lfo_shape: return "Shape";
    case ModCtl::lfo_rate_mode: return "Rate Mode";
    case ModCtl::lfo_feel:
    case ModCtl::step_feel: return "Feel";
    case ModCtl::lfo_retrigger: return "Retrig";
    case ModCtl::lfo_rate: return "Rate";
    case ModCtl::lfo_phase: return "Phase";
    case ModCtl::lfo_track:
    case ModCtl::random_track: return "Track";
    case ModCtl::random_trigger: return "Trigger";
    case ModCtl::random_division: return "Every";
    case ModCtl::random_seed: return "Seed";
    case ModCtl::random_smoothing:
    case ModCtl::macro_smoothing:
    case ModCtl::scene_smooth:
    case ModCtl::gate_smooth: return "Smooth";
    case ModCtl::scene_default: return "Default";
    case ModCtl::macro_value: return "Value";
    case ModCtl::macro_a: return "A"; // issue #441
    case ModCtl::macro_a_inv: return "A Inv";
    case ModCtl::macro_op: return "Op";
    case ModCtl::macro_b: return "B";
    case ModCtl::macro_b_inv: return "B Inv";
    case ModCtl::env_mode: return "Mode";
    case ModCtl::env_trigger: return "Trigger";
    case ModCtl::env_every: return "Every";
    case ModCtl::env_track:
    case ModCtl::note_track: return "Track";
    case ModCtl::env_attack: return "Attack";
    case ModCtl::env_decay: return "Decay";
    case ModCtl::env_sustain: return "Sustain";
    case ModCtl::env_release:
    case ModCtl::note_release: return "Release";
    case ModCtl::env_velocity: return "Velocity";
    case ModCtl::note_source: return "Source";
    case ModCtl::note_low:
    case ModCtl::gate_low: return "Low";
    case ModCtl::note_high:
    case ModCtl::gate_high: return "High";
    case ModCtl::gate_on: return "Gate";
    case ModCtl::gate_low_to: return "Low To";
    case ModCtl::gate_high_to: return "High To";
    case ModCtl::note_glide:
    case ModCtl::step_glide: return "Glide";
    case ModCtl::step_count: return "Count";
    case ModCtl::step_length: return "Length";
    case ModCtl::step_retrigger: return "Retrig";
    case ModCtl::count: break;
    }
    return "";
}

std::span<const ModCtl> mod_type_choices(ModType type) noexcept
{
    switch (type) {
    case ModType::lfo: return lfo_choices;
    case ModType::random: return random_choices;
    case ModType::env: return env_choices;
    case ModType::note: return note_choices;
    case ModType::step: return step_choices;
    case ModType::macro: return macro_choices; // issue #441
    default: return {};
    }
}

std::span<const ModCtl> mod_type_knobs(ModType type) noexcept
{
    switch (type) {
    case ModType::lfo: return lfo_knobs;
    case ModType::random: return random_knobs;
    case ModType::macro: return macro_knobs;
    case ModType::env: return env_knobs;
    case ModType::note: return note_knobs;
    case ModType::step: return step_knobs;
    case ModType::scene: return scene_knobs;
    default: return {};
    }
}

bool mod_type_has_controls(ModType type) noexcept
{
    return !mod_type_choices(type).empty() || !mod_type_knobs(type).empty();
}

ModCtlRows mod_type_rows(ModType type) noexcept
{
    if (type == ModType::env) {
        return {env_top, env_bottom};
    }
    if (type == ModType::step) {
        return {step_top, step_bottom};
    }
    if (type == ModType::macro) {
        return {macro_top, macro_bottom}; // issue #441
    }
    if (type == ModType::scene) {
        return {{}, scene_bottom};
    }
    return {mod_type_choices(type), mod_type_knobs(type)};
}

ModCtlRows mod_gate_rows() noexcept
{
    return {gate_top, gate_bottom};
}

int mod_type_columns(ModType type) noexcept
{
    switch (type) {
    case ModType::env:
    case ModType::macro: return mods::ctl_cols_max; // issue #441: A, INV, Op, B, INV
    case ModType::step: return mods::step_cols;
    case ModType::scene: return mods::scene_cols;
    default: return mods::ctl_cols;
    }
}

std::size_t mod_ctl_setting(ModCtl ctl, const ModulatorSettings& s) noexcept
{
    switch (ctl) {
    case ModCtl::lfo_shape: return at(LfoSetting::shape);
    case ModCtl::lfo_rate_mode: return at(LfoSetting::rate_mode);
    case ModCtl::lfo_feel: return at(LfoSetting::feel);
    case ModCtl::lfo_retrigger: return at(LfoSetting::retrigger);
    case ModCtl::lfo_rate: return lfo_free(s) ? at(LfoSetting::free_hz) : at(LfoSetting::division);
    case ModCtl::lfo_phase: return at(LfoSetting::phase_deg);
    case ModCtl::lfo_track: return at(LfoSetting::note_track);
    case ModCtl::random_trigger: return at(RandomSetting::trigger);
    case ModCtl::random_division: return at(RandomSetting::division);
    case ModCtl::random_seed: return at(RandomSetting::seed);
    case ModCtl::random_smoothing: return at(RandomSetting::smoothing_ms);
    case ModCtl::random_track: return at(RandomSetting::note_track);
    case ModCtl::macro_value: return at(MacroSetting::value);
    case ModCtl::macro_smoothing: return at(MacroSetting::smoothing_ms);
    case ModCtl::macro_a: return at(MacroSetting::a); // issue #441
    case ModCtl::macro_a_inv: return at(MacroSetting::a_inv);
    case ModCtl::macro_op: return at(MacroSetting::op);
    case ModCtl::macro_b: return at(MacroSetting::b);
    case ModCtl::macro_b_inv: return at(MacroSetting::b_inv);
    case ModCtl::env_mode: return at(EnvSetting::mode);
    case ModCtl::env_trigger: return at(EnvSetting::trigger);
    case ModCtl::env_every: return at(EnvSetting::grid_division);
    case ModCtl::env_track: return at(EnvSetting::note_track);
    case ModCtl::env_attack: return at(EnvSetting::attack_ms);
    case ModCtl::env_decay: return at(EnvSetting::decay_ms);
    case ModCtl::env_sustain: return at(EnvSetting::sustain);
    case ModCtl::env_release: return at(EnvSetting::release_ms);
    case ModCtl::env_velocity: return at(EnvSetting::velocity);
    case ModCtl::note_source: return at(NoteSetting::source);
    case ModCtl::note_low: return at(NoteSetting::low);
    case ModCtl::note_high: return at(NoteSetting::high);
    case ModCtl::note_glide: return at(NoteSetting::glide_ms);
    case ModCtl::note_release: return at(NoteSetting::release);
    case ModCtl::note_track: return at(NoteSetting::note_track);
    case ModCtl::step_count: return at(StepSetting::count);
    case ModCtl::step_length: return at(StepSetting::length);
    case ModCtl::step_feel: return at(StepSetting::feel);
    case ModCtl::step_glide: return at(StepSetting::glide_ms);
    case ModCtl::step_retrigger: return at(StepSetting::retrigger);
    case ModCtl::scene_default: return at(engine::SceneModSetting::default_value);
    case ModCtl::scene_smooth: return at(engine::SceneModSetting::smooth_ms);
    case ModCtl::gate_on: return at(GateSetting::on);
    case ModCtl::gate_low: return at(GateSetting::low);
    case ModCtl::gate_low_to: return at(GateSetting::low_to);
    case ModCtl::gate_high: return at(GateSetting::high);
    case ModCtl::gate_high_to: return at(GateSetting::high_to);
    case ModCtl::gate_smooth: return at(GateSetting::smooth_ms);
    case ModCtl::count: break;
    }
    return 0;
}

bool mod_ctl_dim(ModCtl ctl, const ModulatorSettings& s) noexcept
{
    const bool random_note = choice(s, RandomSetting::trigger) == static_cast<int>(engine::RandomTrigger::note);
    switch (ctl) {
    case ModCtl::lfo_feel: return lfo_free(s);
    case ModCtl::lfo_track: return choice(s, LfoSetting::retrigger) != static_cast<int>(engine::LfoRetrigger::note);
    case ModCtl::random_division: return random_note;
    case ModCtl::random_track: return !random_note;
    case ModCtl::env_every: return !env_grid(s);
    case ModCtl::env_track:
    case ModCtl::env_velocity: return env_grid(s); // GRID peaks at 1 (0138)
    case ModCtl::env_sustain:
    case ModCtl::env_release: return env_ad(s);
    case ModCtl::note_release: return choice(s, NoteSetting::source) == static_cast<int>(engine::NoteSource::aftertouch);
    case ModCtl::macro_value: // issue #441: no input reads it
        return choice(s, MacroSetting::a) != 0 && choice(s, MacroSetting::b) != static_cast<int>(engine::macro_b_knob);
    case ModCtl::macro_op:
    case ModCtl::macro_b_inv: return choice(s, MacroSetting::b) == 0; // B NONE
    case ModCtl::gate_low:
    case ModCtl::gate_low_to:
    case ModCtl::gate_high:
    case ModCtl::gate_high_to:
    case ModCtl::gate_smooth: return !mod_gate_on(s);
    default: return false;
    }
}

std::span<const std::string_view> mod_ctl_choices(ModCtl ctl) noexcept
{
    switch (ctl) {
    case ModCtl::lfo_shape: return shape_choices;
    case ModCtl::lfo_rate_mode: return rate_mode_choices;
    case ModCtl::lfo_feel:
    case ModCtl::step_feel: return feel_choices;
    case ModCtl::lfo_retrigger: return retrigger_choices;
    case ModCtl::random_trigger:
    case ModCtl::env_trigger: return trigger_choices;
    case ModCtl::env_mode: return env_mode_choices;
    case ModCtl::env_every: return env_every_choices;
    case ModCtl::note_source: return note_source_choices;
    case ModCtl::note_release: return note_release_choices;
    case ModCtl::step_count: return step_count_names;
    case ModCtl::step_length: return grid_names;
    case ModCtl::step_retrigger: return step_retrigger_choices;
    case ModCtl::gate_on: return gate_on_choices;
    case ModCtl::macro_a_inv:
    case ModCtl::macro_b_inv: return macro_inv_choices; // issue #441
    case ModCtl::macro_op: return macro_op_choices;
    default: return {};
    }
}

int mod_ctl_index(ModCtl ctl, const ModulatorSettings& s) noexcept
{
    const auto n = static_cast<int>(mod_ctl_choices(ctl).size());
    if (n == 0) {
        return 0;
    }
    if (ctl == ModCtl::step_count) {
        return step_count_index(s);
    }
    return std::clamp(static_cast<int>(std::lround(s.values[mod_ctl_setting(ctl, s)])), 0, n - 1);
}

ValueSpec mod_ctl_spec(ModCtl ctl, const ModulatorSettings& s)
{
    // The default (a double-click's reset): the type's, in the rate mode shown.
    auto def = engine::default_modulator_settings(mod_ctl_type(ctl));
    if (ctl == ModCtl::lfo_rate) {
        put(def, LfoSetting::rate_mode, get(s, LfoSetting::rate_mode));
    }
    const float d = mod_ctl_value(ctl, def);
    switch (ctl) {
    case ModCtl::lfo_rate:
        if (lfo_free(s)) {
            return ValueSpec{0.0f, 1.0f, d, 2, Curve::linear, ""};
        }
        return ValueSpec{0.0f, static_cast<float>(engine::lfo_division_count - 1), d, 0, Curve::linear, ""};
    case ModCtl::lfo_phase: return ValueSpec{0.0f, 360.0f, d, 0, Curve::linear, "DEG"};
    case ModCtl::lfo_track:
    case ModCtl::random_track:
    case ModCtl::env_track:
    case ModCtl::note_track: return ValueSpec{0.0f, track_sel_step, d, 0, Curve::linear, ""};
    case ModCtl::random_division:
        return ValueSpec{0.0f, static_cast<float>(engine::random_division_count - 1), d, 0, Curve::linear, ""};
    case ModCtl::random_seed: return ValueSpec{0.0f, engine::random_seed_max, d, 0, Curve::linear, ""};
    case ModCtl::random_smoothing:
    case ModCtl::macro_smoothing:
    case ModCtl::env_attack:
    case ModCtl::env_decay:
    case ModCtl::env_release:
    case ModCtl::note_glide:
    case ModCtl::step_glide:
    case ModCtl::scene_smooth:
    case ModCtl::gate_smooth: return ValueSpec{0.0f, 1.0f, d, 2, Curve::linear, ""};
    case ModCtl::gate_low:
    case ModCtl::gate_low_to:
    case ModCtl::gate_high:
    case ModCtl::gate_high_to:
    case ModCtl::macro_value:
    case ModCtl::scene_default:
    case ModCtl::env_sustain:
    case ModCtl::env_velocity: return ValueSpec{0.0f, 100.0f, d, 0, Curve::linear, "%"};
    case ModCtl::note_low:
    case ModCtl::note_high: return ValueSpec{0.0f, engine::note_window_max, d, 0, Curve::linear, ""};
    case ModCtl::macro_a: return ValueSpec{0.0f, engine::macro_a_choices - 1.0f, d, 0, Curve::linear, ""}; // #441
    case ModCtl::macro_b: return ValueSpec{0.0f, engine::macro_b_choices - 1.0f, d, 0, Curve::linear, ""};
    default: break;
    }
    return ValueSpec{};
}

float mod_ctl_value(ModCtl ctl, const ModulatorSettings& s) noexcept
{
    const float v = s.values[mod_ctl_setting(ctl, s)];
    switch (ctl) {
    case ModCtl::lfo_rate: return lfo_free(s) ? to_unit(log_spec(ctl), v) : std::round(v);
    case ModCtl::lfo_track:
    case ModCtl::random_track:
    case ModCtl::env_track:
    case ModCtl::note_track: return track_step(v);
    case ModCtl::random_smoothing:
    case ModCtl::macro_smoothing:
    case ModCtl::env_attack:
    case ModCtl::env_decay:
    case ModCtl::env_release:
    case ModCtl::note_glide:
    case ModCtl::step_glide:
    case ModCtl::scene_smooth:
    case ModCtl::gate_smooth: return to_unit(log_spec(ctl), v);
    case ModCtl::gate_low:
    case ModCtl::gate_low_to:
    case ModCtl::gate_high:
    case ModCtl::gate_high_to:
    case ModCtl::macro_value:
    case ModCtl::scene_default:
    case ModCtl::env_sustain:
    case ModCtl::env_velocity: return v * 100.0f;
    case ModCtl::step_count: return static_cast<float>(step_count_index(s)); // its place in the order offered
    default: return v;
    }
}

float mod_ctl_setting_value(ModCtl ctl, const ModulatorSettings& s, float value) noexcept
{
    switch (ctl) {
    case ModCtl::lfo_rate:
        return lfo_free(s) ? from_unit(log_spec(ctl), value)
                           : std::clamp(std::round(value), 0.0f, static_cast<float>(engine::lfo_division_count - 1));
    case ModCtl::lfo_track:
    case ModCtl::random_track:
    case ModCtl::env_track:
    case ModCtl::note_track: return track_setting(value);
    case ModCtl::random_division:
        return std::clamp(std::round(value), 0.0f, static_cast<float>(engine::random_division_count - 1));
    case ModCtl::random_seed: return std::clamp(std::round(value), 0.0f, engine::random_seed_max);
    case ModCtl::random_smoothing:
    case ModCtl::macro_smoothing:
    case ModCtl::env_attack:
    case ModCtl::env_decay:
    case ModCtl::env_release:
    case ModCtl::note_glide:
    case ModCtl::step_glide:
    case ModCtl::scene_smooth:
    case ModCtl::gate_smooth: return from_unit(log_spec(ctl), value);
    case ModCtl::gate_low:
    case ModCtl::gate_low_to:
    case ModCtl::gate_high:
    case ModCtl::gate_high_to:
        // Whole percent: the float a STEP's value, a SCENE's bar and a MACRO
        // at that percent have, so LOW = HIGH switches exactly (ADR 0343).
        return std::clamp(std::round(value) / 100.0f, 0.0f, 1.0f);
    case ModCtl::macro_value:
    case ModCtl::scene_default:
    case ModCtl::env_sustain:
    case ModCtl::env_velocity: return std::clamp(value / 100.0f, 0.0f, 1.0f);
    case ModCtl::lfo_phase: return std::clamp(value, 0.0f, 360.0f);
    case ModCtl::note_low:
    case ModCtl::note_high: return std::clamp(std::round(value), 0.0f, engine::note_window_max); // whole notes
    case ModCtl::step_count: return step_count_stored(static_cast<int>(std::lround(value)));
    case ModCtl::macro_a: return std::clamp(std::round(value), 0.0f, engine::macro_a_choices - 1.0f); // #441
    case ModCtl::macro_b: return std::clamp(std::round(value), 0.0f, engine::macro_b_choices - 1.0f);
    default: return value; // a choice's index
    }
}

std::string mod_ctl_text(ModCtl ctl, const ModulatorSettings& s, float value)
{
    const float v = mod_ctl_setting_value(ctl, s, value);
    switch (ctl) {
    case ModCtl::lfo_rate: {
        if (lfo_free(s)) {
            return hz_text(std::max(v, engine::lfo_min_hz));
        }
        auto t = s;
        t.values[at(LfoSetting::division)] = v;
        return lfo_rate_text(t); // with its feel: "1/8T"
    }
    case ModCtl::lfo_phase: return std::to_string(static_cast<int>(std::lround(v))) + " DEG";
    case ModCtl::lfo_track:
    case ModCtl::random_track:
    case ModCtl::env_track:
    case ModCtl::note_track: return mod_track_text(v);
    case ModCtl::random_division: return std::string(pick(grid_names, static_cast<int>(v)));
    case ModCtl::random_seed: return std::to_string(static_cast<int>(v));
    case ModCtl::random_smoothing:
    case ModCtl::macro_smoothing:
    case ModCtl::env_attack:
    case ModCtl::env_decay:
    case ModCtl::env_release:
    case ModCtl::note_glide:
    case ModCtl::step_glide:
    case ModCtl::scene_smooth:
    case ModCtl::gate_smooth: return ms_text(v);
    case ModCtl::gate_low:
    case ModCtl::gate_low_to:
    case ModCtl::gate_high:
    case ModCtl::gate_high_to:
    case ModCtl::macro_value:
    case ModCtl::scene_default:
    case ModCtl::env_sustain:
    case ModCtl::env_velocity: return std::to_string(static_cast<int>(std::lround(v * 100.0f))) + "%";
    case ModCtl::note_low:
    case ModCtl::note_high: {
        const int n = static_cast<int>(std::lround(v));
        return note_pitched(s) ? note_name(n) : std::to_string(n); // C3 = 60
    }
    case ModCtl::step_count: return std::string(pick(step_count_names, static_cast<int>(std::lround(value))));
    case ModCtl::macro_a: // issue #441: KNOB, M1 ..
        return v < 1.0f ? std::string("KNOB") : mod_slot_name(static_cast<std::size_t>(v) - 1);
    case ModCtl::macro_b: // NONE, KNOB, M1 ..
        return v < 1.0f ? std::string("NONE") : v < 2.0f ? std::string("KNOB") : mod_slot_name(static_cast<std::size_t>(v) - 2);
    default: break;
    }
    const auto names = mod_ctl_choices(ctl);
    return names.empty() ? std::string() : std::string(pick(names, static_cast<int>(std::lround(v))));
}

std::string mod_length_text(const ModulatorSettings& s, int index)
{
    const auto v = static_cast<float>(index);
    if (s.type == ModType::lfo) {
        auto synced = s;
        put(synced, LfoSetting::rate_mode, static_cast<float>(engine::LfoRateMode::synced));
        return mod_ctl_text(ModCtl::lfo_rate, synced, v);
    }
    if (s.type == ModType::random) {
        return mod_ctl_text(ModCtl::random_division, s, v);
    }
    return s.type == ModType::step ? mod_ctl_text(ModCtl::step_length, s, v) : std::string();
}

bool set_mod_ctl(ViewModel& model, std::size_t modulator, ModCtl ctl, float value)
{
    if (modulator >= engine::modulator_count || ctl >= ModCtl::count) {
        return false;
    }
    const auto& s = model.modulators().settings[modulator];
    if (!mod_ctl_fits(ctl, s.type)) {
        return false;
    }
    float v = mod_ctl_setting_value(ctl, s, value);
    if (ctl == ModCtl::macro_a || ctl == ModCtl::macro_b) {
        // Issue #441: a MACRO doesn't read itself: the step past it, the way
        // the knob moves (back from the top).
        const bool a = ctl == ModCtl::macro_a;
        const float self = a ? engine::macro_a_of(modulator) : engine::macro_b_of(modulator);
        const float top = (a ? engine::macro_a_choices : engine::macro_b_choices) - 1.0f;
        if (v == self) {
            const float up = self + 1.0f;
            v = s.values[mod_ctl_setting(ctl, s)] < self && up <= top ? up : self - 1.0f;
        }
    }
    // The GATE's LOW and HIGH push each other along (issue #299): the other
    // first, so LOW is never above HIGH. Both in one undo step, keyed as the
    // knob turned (issue #454: a drag that pushes is still one step).
    std::optional<SetHistory::Transaction> step;
    if (ctl == ModCtl::gate_low || ctl == ModCtl::gate_high) {
        std::string label = mod_slot_name(modulator) + ' ' + std::string(mod_type_name(s.type)) +
                            (ctl == ModCtl::gate_low ? " GATE LOW" : " GATE HIGH");
        step.emplace(model.history(), std::move(label), UndoScope::of_modulators(),
                     merge_key("mod.setting", modulator, mod_ctl_setting(ctl, s)));
    }
    if (ctl == ModCtl::gate_low && v > get(s, GateSetting::high) &&
        !model.set_modulator_setting(modulator, at(GateSetting::high), v)) {
        return false;
    }
    if (ctl == ModCtl::gate_high && v < get(s, GateSetting::low) &&
        !model.set_modulator_setting(modulator, at(GateSetting::low), v)) {
        return false;
    }
    return model.set_modulator_setting(modulator, mod_ctl_setting(ctl, s), v);
}

bool set_mod_choice(ViewModel& model, std::size_t modulator, ModCtl ctl, int index)
{
    if (modulator >= engine::modulator_count || !mod_ctl_is_choice(ctl)) {
        return false;
    }
    const auto& s = model.modulators().settings[modulator];
    const auto n = static_cast<int>(mod_ctl_choices(ctl).size());
    if (!mod_ctl_fits(ctl, s.type) || index < 0 || index >= n) {
        return false;
    }
    return model.set_modulator_setting(modulator, mod_ctl_setting(ctl, s), mod_choice_setting_value(ctl, index));
}

float mod_choice_setting_value(ModCtl ctl, int index) noexcept
{
    return ctl == ModCtl::step_count ? step_count_stored(index) : static_cast<float>(index);
}

bool press_mod_choice(ViewModel& model, std::size_t modulator, ModCtl ctl)
{
    if (modulator >= engine::modulator_count || !mod_ctl_is_choice(ctl)) {
        return false;
    }
    const auto& s = model.modulators().settings[modulator];
    return set_mod_choice(model, modulator, ctl,
                          next_choice(mod_ctl_index(ctl, s), static_cast<int>(mod_ctl_choices(ctl).size())));
}

ModulatorSettings mod_type_settings(ModType type, bool on)
{
    auto s = engine::default_modulator_settings(type);
    s.on = on;
    return s;
}

bool set_mod_type(ViewModel& model, std::size_t modulator, ModType type)
{
    if (modulator >= engine::modulator_count || type == ModType::none) {
        return false;
    }
    const auto& s = model.modulators().settings[modulator];
    if (s.type == type) {
        return false;
    }
    return model.set_modulator(modulator, // ON and the GATE kept (ADR 0343); Track on the selected track (ADR 0411)
                               on_selected_track(engine::modulator_settings_as(s, type), model.mod_selected_track()));
}

bool set_mod_step(ViewModel& model, std::size_t modulator, std::size_t step, float value)
{
    if (modulator >= engine::modulator_count || step >= engine::step_max_count) {
        return false;
    }
    const auto& s = model.modulators().settings[modulator];
    if (s.type != ModType::step) {
        return false;
    }
    const float v = std::clamp(value, 0.0f, 1.0f);
    const auto setting = engine::step_value_setting(step);
    if (s.values[setting] == v) {
        return true; // already there: no command
    }
    return model.set_modulator_setting(modulator, setting, v);
}

std::optional<float> mod_step_value(const ViewModel& model, std::size_t modulator, std::size_t step)
{
    if (modulator >= engine::modulator_count || step >= engine::step_max_count) {
        return std::nullopt;
    }
    const auto& s = model.modulators().settings[modulator];
    if (s.type != ModType::step) {
        return std::nullopt;
    }
    return s.values[engine::step_value_setting(step)];
}

bool StepPainter::press(ViewModel& model, std::size_t modulator, const StepGridLayout& grid, int x, int y)
{
    down_ = false;
    const int step = step_at(grid, x);
    if (step < 0 || !mod_step_value(model, modulator, 0)) {
        return false;
    }
    const float v = step_value_at(grid, y);
    if (!set_mod_step(model, modulator, static_cast<std::size_t>(step), v)) {
        return false;
    }
    down_ = true;
    last_step_ = step;
    last_value_ = v;
    return true;
}

bool StepPainter::drag(ViewModel& model, std::size_t modulator, const StepGridLayout& grid, int x, int y)
{
    if (!down_) {
        return false;
    }
    const int step = step_at(grid, x);
    if (step < 0) {
        return false;
    }
    const float v = step_value_at(grid, y);
    bool ok = true;
    if (step == last_step_ || last_step_ < 0) {
        ok = set_mod_step(model, modulator, static_cast<std::size_t>(step), v);
    } else {
        // Each step from the one after the last to this one, on the line
        // between the two values (a swipe faster than a step a move).
        const int dir = step > last_step_ ? 1 : -1;
        const int n = std::abs(step - last_step_);
        for (int k = 1; k <= n; ++k) {
            const float t = static_cast<float>(k) / static_cast<float>(n);
            const float vk = std::round((last_value_ + (v - last_value_) * t) * 100.0f) / 100.0f;
            ok = set_mod_step(model, modulator, static_cast<std::size_t>(last_step_ + dir * k), vk) && ok;
        }
    }
    last_step_ = step;
    last_value_ = v;
    return ok;
}

// ---------------------------------------------------------------------------
// SCENE (issue #259, ADR 0303)

std::optional<float> mod_scene_value(const ViewModel& model, std::size_t modulator, engine::SceneId scene)
{
    if (modulator >= engine::modulator_count || model.modulators().settings[modulator].type != ModType::scene) {
        return std::nullopt;
    }
    for (const auto& v : model.modulators().scene_values[modulator]) {
        if (v.scene == scene) {
            return v.value;
        }
    }
    return std::nullopt;
}

bool set_mod_scene(ViewModel& model, std::size_t modulator, engine::SceneId scene, float value)
{
    if (modulator >= engine::modulator_count || model.modulators().settings[modulator].type != ModType::scene ||
        value != value) {
        return false;
    }
    const float v = std::clamp(value, 0.0f, 1.0f);
    if (mod_scene_value(model, modulator, scene) == v) {
        return true; // already there: no command
    }
    return model.set_modulator_scene_value(modulator, scene, v);
}

bool unset_mod_scene(ViewModel& model, std::size_t modulator, engine::SceneId scene)
{
    if (!mod_scene_value(model, modulator, scene)) {
        return false;
    }
    return model.unset_modulator_scene_value(modulator, scene);
}

std::optional<engine::SceneId> scene_at(const ViewModel& model, std::size_t position)
{
    const auto& scenes = model.scenes().scenes;
    if (position >= scenes.size()) {
        return std::nullopt;
    }
    return scenes[position].id;
}

std::optional<std::size_t> current_scene_position(const ViewModel& model)
{
    const auto now = model.modulators().scene;
    if (now == engine::no_scene) {
        return std::nullopt;
    }
    const auto& v = model.scenes();
    const auto i = v.index_of(now);
    if (i >= v.scenes.size()) {
        return std::nullopt;
    }
    return i;
}

float mod_scene_default(const ViewModel& model, std::size_t modulator) noexcept
{
    if (modulator >= engine::modulator_count) {
        return 0.0f;
    }
    const auto& s = model.modulators().settings[modulator];
    return s.type == ModType::scene ? get(s, engine::SceneModSetting::default_value) : 0.0f;
}

std::string scene_bar_name(const ViewModel& model, std::size_t position)
{
    const auto& scenes = model.scenes().scenes;
    if (position >= scenes.size()) {
        return {};
    }
    const auto& name = scenes[position].contents.name;
    return scene_number(position) + (name.empty() ? std::string() : " " + name);
}

bool ScenePainter::set_bar(ViewModel& model, std::size_t modulator, std::size_t bar, float value) const
{
    if (bar == 0) {
        return set_mod_ctl(model, modulator, ModCtl::scene_default, value * 100.0f);
    }
    const auto id = scene_at(model, first_ + bar - 1);
    return id && set_mod_scene(model, modulator, *id, value);
}

bool ScenePainter::press(ViewModel& model, std::size_t modulator, const SceneGridLayout& grid, std::size_t first, int x,
                         int y)
{
    down_ = false;
    const int bar = scene_bar_at(grid, x);
    if (bar < 0 || modulator >= engine::modulator_count ||
        model.modulators().settings[modulator].type != ModType::scene) {
        return false;
    }
    first_ = first;
    const float v = scene_value_at(grid, y);
    if (!set_bar(model, modulator, static_cast<std::size_t>(bar), v)) {
        return false;
    }
    down_ = true;
    last_bar_ = bar;
    last_value_ = v;
    return true;
}

bool ScenePainter::drag(ViewModel& model, std::size_t modulator, const SceneGridLayout& grid, std::size_t first, int x,
                        int y)
{
    if (!down_ || first != first_) {
        return false; // the page turned under the press
    }
    const int bar = scene_bar_at(grid, x, true);
    if (bar < 0) {
        return false;
    }
    const float v = scene_value_at(grid, y);
    bool ok = true;
    if (bar == last_bar_ || last_bar_ < 0) {
        ok = set_bar(model, modulator, static_cast<std::size_t>(bar), v);
    } else {
        // Each bar from the one after the last to this one, on the line
        // between the two values (a swipe faster than a bar a move).
        const int dir = bar > last_bar_ ? 1 : -1;
        const int n = std::abs(bar - last_bar_);
        for (int k = 1; k <= n; ++k) {
            const float t = static_cast<float>(k) / static_cast<float>(n);
            const float vk = std::round((last_value_ + (v - last_value_) * t) * 100.0f) / 100.0f;
            ok = set_bar(model, modulator, static_cast<std::size_t>(last_bar_ + dir * k), vk) && ok;
        }
    }
    last_bar_ = bar;
    last_value_ = v;
    return ok;
}

bool ScenePainter::unset(ViewModel& model, std::size_t modulator, const SceneGridLayout& grid, std::size_t first, int x)
{
    const int bar = scene_bar_at(grid, x);
    if (bar <= 0) {
        return false; // nothing, or DEFAULT (it has no unset)
    }
    const auto id = scene_at(model, first + static_cast<std::size_t>(bar) - 1);
    return id && unset_mod_scene(model, modulator, *id);
}

std::optional<std::size_t> ScenePainter::touched_position() const noexcept
{
    if (last_bar_ <= 0) {
        return std::nullopt;
    }
    return first_ + static_cast<std::size_t>(last_bar_) - 1;
}

// ---------------------------------------------------------------------------
// MIDI learn

std::string mod_action_name(const ModAction& a)
{
    if (a.kind == ModAction::Kind::page) {
        return std::string(prefix) + "page";
    }
    if (a.kind == ModAction::Kind::targets) {
        return std::string(prefix) + "targets";
    }
    if (a.kind == ModAction::Kind::scene_page) {
        return std::string(prefix) + (a.step == 0 ? "scene_prev" : "scene_next"); // issue #259
    }
    if (a.kind == ModAction::Kind::gate_page) {
        return std::string(prefix) + "gate_page"; // issue #299
    }
    char b[32];
    if (a.kind == ModAction::Kind::target) {
        std::snprintf(b, sizeof b, "sel_target_%02u_%s", static_cast<unsigned>(a.row + 1),
                      a.handle == ModHandle::from ? "from" : "to");
        return std::string(prefix) + b;
    }
    static constexpr std::array<std::string_view, 3> kinds{"on", "select", "asn"};
    std::snprintf(b, sizeof b, "m%02u_", static_cast<unsigned>(a.modulator + 1));
    if (a.kind == ModAction::Kind::ctl) {
        return std::string(prefix) + b + std::string(mod_ctl_key(a.ctl));
    }
    if (a.kind == ModAction::Kind::pickup) {
        return std::string(prefix) + b + "macro_pickup"; // issue #128
    }
    if (a.kind == ModAction::Kind::type) {
        return std::string(prefix) + b + "type"; // issue #242
    }
    if (a.kind == ModAction::Kind::step) {
        char v[16];
        std::snprintf(v, sizeof v, "step_v%02u", static_cast<unsigned>(a.step + 1));
        return std::string(prefix) + b + v;
    }
    if (a.kind == ModAction::Kind::scene) {
        char v[24];
        std::snprintf(v, sizeof v, "scene_v%02u", static_cast<unsigned>(a.step + 1)); // issue #259
        return std::string(prefix) + b + v;
    }
    return std::string(prefix) + b + std::string(kinds[static_cast<std::size_t>(a.kind)]);
}

std::optional<ModAction> parse_mod_action(std::string_view name)
{
    if (!name.starts_with(prefix)) {
        return std::nullopt;
    }
    name.remove_prefix(prefix.size());
    if (name == "page") {
        return ModAction{ModAction::Kind::page, 0};
    }
    if (name == "targets") {
        return ModAction{ModAction::Kind::targets, 0};
    }
    if (name == "gate_page") { // issue #299
        return ModAction{ModAction::Kind::gate_page, 0};
    }
    if (name == "scene_prev" || name == "scene_next") { // issue #259
        return ModAction{ModAction::Kind::scene_page, 0, ModCtl::count, name == "scene_prev" ? 0u : 1u};
    }
    // sel_target_NN_from / _to (issue #124, ADR 0188): the selected
    // modulator's row NN; the old _depth is TO.
    if (constexpr std::string_view t = "sel_target_"; name.starts_with(t)) {
        auto rest = name.substr(t.size());
        std::size_t digits = 0;
        int n = 0;
        while (digits < rest.size() && digits < 3 && rest[digits] >= '0' && rest[digits] <= '9') {
            n = n * 10 + (rest[digits] - '0');
            ++digits;
        }
        const auto end = rest.substr(digits);
        if (digits < 2 || (end != "_from" && end != "_to" && end != "_depth") || n < 1 ||
            n > static_cast<int>(engine::mod_assignment_capacity)) {
            return std::nullopt;
        }
        ModAction a;
        a.kind = ModAction::Kind::target;
        a.row = static_cast<std::size_t>(n - 1);
        a.handle = end == "_from" ? ModHandle::from : ModHandle::to;
        return a;
    }
    // mNN_<kind>
    if (name.size() < 5 || name[0] != 'm' || name[1] < '0' || name[1] > '9' || name[2] < '0' || name[2] > '9' ||
        name[3] != '_') {
        return std::nullopt;
    }
    const int n = (name[1] - '0') * 10 + (name[2] - '0');
    if (n < 1 || n > static_cast<int>(engine::modulator_count)) {
        return std::nullopt;
    }
    const auto kind = name.substr(4);
    ModAction a;
    a.modulator = static_cast<std::size_t>(n - 1);
    if (kind == "on") {
        a.kind = ModAction::Kind::on;
    } else if (kind == "select") {
        a.kind = ModAction::Kind::select;
    } else if (kind == "asn") {
        a.kind = ModAction::Kind::asn;
    } else if (kind == "macro_pickup") {
        a.kind = ModAction::Kind::pickup; // issue #128
    } else if (kind == "type") {
        a.kind = ModAction::Kind::type; // issue #242
    } else if (kind.size() == 8 && kind.starts_with("step_v") && kind[6] >= '0' && kind[6] <= '9' && kind[7] >= '0' &&
               kind[7] <= '9') {
        const int v = (kind[6] - '0') * 10 + (kind[7] - '0'); // step_v01 .. step_v16
        if (v < 1 || v > static_cast<int>(engine::step_max_count)) {
            return std::nullopt;
        }
        a.kind = ModAction::Kind::step;
        a.step = static_cast<std::size_t>(v - 1);
    } else if (constexpr std::string_view sv = "scene_v"; kind.starts_with(sv) && kind.size() >= sv.size() + 2 &&
                                                         kind.size() <= sv.size() + 3) {
        // scene_v01 .. scene_v99, scene_v100 .. (issue #259): by position.
        int v = 0;
        for (const char c : kind.substr(sv.size())) {
            if (c < '0' || c > '9') {
                return std::nullopt;
            }
            v = v * 10 + (c - '0');
        }
        if (v < 1) {
            return std::nullopt;
        }
        a.kind = ModAction::Kind::scene;
        a.step = static_cast<std::size_t>(v - 1);
    } else {
        for (std::size_t c = 0; c < mod_ctl_count; ++c) {
            if (kind == mod_ctl_key(static_cast<ModCtl>(c))) {
                a.kind = ModAction::Kind::ctl;
                a.ctl = static_cast<ModCtl>(c);
                return a;
            }
        }
        return std::nullopt;
    }
    return a;
}

std::size_t migrate_mod_depth_actions(engine::Mapping& mapping)
{
    std::size_t renamed = 0;
    for (auto& b : mapping.bindings) {
        if (b.action.type != engine::ActionType::app || !b.action.app.ends_with("_depth")) {
            continue;
        }
        const auto a = parse_mod_action(b.action.app);
        if (a && a->kind == ModAction::Kind::target) {
            b.action.app = mod_action_name(*a); // _to
            ++renamed;
        }
    }
    return renamed;
}

bool is_mod_value_action(std::string_view name)
{
    const auto a = parse_mod_action(name);
    return a && ((a->kind == ModAction::Kind::ctl && !mod_ctl_is_choice(a->ctl)) || a->kind == ModAction::Kind::step ||
                 a->kind == ModAction::Kind::target || a->kind == ModAction::Kind::scene);
}

std::string mod_panel_id(std::size_t modulator)
{
    char b[16];
    std::snprintf(b, sizeof b, "mod_m%02u", static_cast<unsigned>(modulator + 1));
    return b;
}

KnobPanel mod_knob_panel(std::size_t modulator, const engine::ModulatorSettings& s, std::size_t scene_first,
                         std::size_t scenes_shown, bool gate)
{
    // Issue #238 (ADR 0275): reading order; issue #242 (ADR 0279): the
    // choices with the knobs, the type squares first (the header).
    KnobPanel p;
    p.id = mod_panel_id(modulator);
    if (modulator >= engine::modulator_count || s.type == ModType::none) {
        return p;
    }
    p.add(mod_action_name({ModAction::Kind::type, modulator}),
          KnobControlKind::choice(static_cast<int>(mod_editor_types.size())));
    const auto row = [&](std::span<const ModCtl> ctls) {
        for (const auto c : ctls) {
            p.add(mod_action_name({ModAction::Kind::ctl, modulator, c}),
                  mod_ctl_is_choice(c) ? KnobControlKind::choice(static_cast<int>(mod_ctl_choices(c).size()))
                                       : KnobControlKind{});
        }
    };
    if (gate) { // issue #299: its page instead of the type's settings
        row(gate_top);
        row(gate_bottom);
        return p;
    }
    if (s.type == ModType::scene) {
        // Issue #259 (ADR 0303): Default, Smooth, then the bars in view.
        row(scene_knobs);
        for (std::size_t i = 0; i < scenes_shown; ++i) {
            p.add(mod_action_name({ModAction::Kind::scene, modulator, ModCtl::count, scene_first + i}));
        }
        return p;
    }
    const auto rows = mod_type_rows(s.type);
    row(rows.top);
    if (s.type == ModType::step) {
        for (std::size_t i = 0; i < step_count_of(s); ++i) {
            p.add(mod_action_name({ModAction::Kind::step, modulator, ModCtl::count, i}));
        }
    }
    row(rows.bottom);
    if (s.type == ModType::macro) {
        // Its Knob choice, after Value and Smooth (issue #441: the top row is the inputs').
        p.add(mod_action_name({ModAction::Kind::pickup, modulator}), KnobControlKind::choice(2));
    }
    return p;
}

bool perform_mod_action(ViewModel& model, ModulatorsUi& ui, const ModAction& action)
{
    switch (action.kind) {
    case ModAction::Kind::page: ui.next_page(); return false;
    case ModAction::Kind::select:
    case ModAction::Kind::asn: ui.select(action.modulator); return false;
    case ModAction::Kind::on: {
        if (action.modulator >= engine::modulator_count) {
            return false;
        }
        const auto& s = model.modulators().settings[action.modulator];
        return s.type != ModType::none && model.set_modulator_on(action.modulator, !s.on);
    }
    case ModAction::Kind::ctl:
        return mod_ctl_is_choice(action.ctl) && press_mod_choice(model, action.modulator, action.ctl);
    case ModAction::Kind::step: return false; // a value action
    case ModAction::Kind::targets: ui.toggle_targets(); return false;
    case ModAction::Kind::gate_page: ui.toggle_gate(); return false; // issue #299
    case ModAction::Kind::target: return false; // a value action (perform_mod_target_value)
    case ModAction::Kind::pickup: return false; // the app's (the mapping), ModulatorsComponent::perform
    case ModAction::Kind::type: return false;   // the panel knobs' only (issue #242)
    case ModAction::Kind::scene: return false;  // a value action (issue #259)
    case ModAction::Kind::scene_page:
        (void)ui.page_scenes(action.step == 0 ? -1 : 1, model.scenes().scenes.size());
        return false;
    }
    return false;
}

bool perform_mod_value(ViewModel& model, const ModAction& action, float normal)
{
    if (action.kind == ModAction::Kind::step) {
        return set_mod_step(model, action.modulator, action.step, std::round(std::clamp(normal, 0.0f, 1.0f) * 100.0f) / 100.0f);
    }
    if (action.kind == ModAction::Kind::scene) {
        const auto id = scene_at(model, action.step);
        return id && set_mod_scene(model, action.modulator, *id, std::round(std::clamp(normal, 0.0f, 1.0f) * 100.0f) / 100.0f);
    }
    if (action.kind != ModAction::Kind::ctl || action.ctl >= ModCtl::count || mod_ctl_is_choice(action.ctl) ||
        action.modulator >= engine::modulator_count) {
        return false;
    }
    const auto& s = model.modulators().settings[action.modulator];
    if (!mod_ctl_fits(action.ctl, s.type)) {
        return false;
    }
    return set_mod_ctl(model, action.modulator, action.ctl, from_normal(mod_ctl_spec(action.ctl, s), normal));
}

std::optional<float> mod_knob_normal(const ViewModel& model, const ModAction& action)
{
    if (action.kind == ModAction::Kind::step) {
        return mod_step_value(model, action.modulator, action.step);
    }
    if (action.kind == ModAction::Kind::scene) {
        // Issue #259: its value, or DEFAULT's while unset (what it sends).
        const auto id = scene_at(model, action.step);
        if (!id || action.modulator >= engine::modulator_count ||
            model.modulators().settings[action.modulator].type != ModType::scene) {
            return std::nullopt;
        }
        return mod_scene_value(model, action.modulator, *id).value_or(mod_scene_default(model, action.modulator));
    }
    if (action.kind != ModAction::Kind::ctl || action.ctl >= ModCtl::count || mod_ctl_is_choice(action.ctl) ||
        action.modulator >= engine::modulator_count) {
        return std::nullopt;
    }
    const auto& s = model.modulators().settings[action.modulator];
    if (!mod_ctl_fits(action.ctl, s.type)) {
        return std::nullopt;
    }
    return to_normal(mod_ctl_spec(action.ctl, s), mod_ctl_value(action.ctl, s));
}

// ---------------------------------------------------------------------------
// Debug

namespace {

ModulatorSettings lfo(engine::LfoShape shape, std::size_t division, engine::LfoFeel feel = engine::LfoFeel::straight)
{
    using engine::LfoSetting;
    auto s = engine::default_modulator_settings(ModType::lfo);
    put(s, LfoSetting::shape, static_cast<float>(shape));
    put(s, LfoSetting::division, static_cast<float>(division));
    put(s, LfoSetting::feel, static_cast<float>(feel));
    return s;
}

ModulatorSettings bank_demo_slot(std::size_t m)
{
    using namespace engine;
    switch (m) {
    case 0: return lfo(LfoShape::sine, lfo_default_division);
    case 1: {
        auto s = lfo(LfoShape::sample_hold, 2, LfoFeel::triplet);
        put(s, LfoSetting::retrigger, static_cast<float>(LfoRetrigger::note));
        put(s, LfoSetting::note_track, 1.0f);
        return s;
    }
    case 2: {
        auto s = default_modulator_settings(ModType::env);
        put(s, EnvSetting::note_track, 0.0f);
        return s;
    }
    case 3: {
        auto s = default_modulator_settings(ModType::env);
        put(s, EnvSetting::mode, static_cast<float>(EnvMode::ad));
        put(s, EnvSetting::trigger, static_cast<float>(EnvTrigger::grid));
        s.on = false;
        return s;
    }
    case 4: return default_modulator_settings(ModType::note);
    case 5: {
        auto s = default_modulator_settings(ModType::note);
        put(s, NoteSetting::source, static_cast<float>(NoteSource::pitch));
        put(s, NoteSetting::release, static_cast<float>(NoteRelease::fall));
        put(s, NoteSetting::note_track, static_cast<float>(mod_note_track_selected));
        put(s, NoteSetting::low, 36.0f);
        put(s, NoteSetting::high, 84.0f);
        return s;
    }
    case 6: {
        auto s = default_modulator_settings(ModType::random);
        put(s, RandomSetting::division, 0.0f);
        put(s, RandomSetting::seed, 42.0f);
        put(s, RandomSetting::smoothing_ms, 30.0f);
        return s;
    }
    case 7: {
        auto s = default_modulator_settings(ModType::random);
        put(s, RandomSetting::trigger, static_cast<float>(RandomTrigger::note));
        put(s, RandomSetting::seed, 7.0f);
        put(s, RandomSetting::note_track, 1.0f);
        return s;
    }
    case 8: {
        auto s = default_modulator_settings(ModType::step);
        static constexpr std::array<float, 16> pattern{1.0f, 0.2f, 0.6f, 0.2f, 0.8f, 0.0f, 0.4f, 0.2f,
                                                       1.0f, 0.3f, 0.7f, 0.1f, 0.5f, 0.9f, 0.2f, 0.6f};
        for (std::size_t i = 0; i < 16; ++i) {
            s.values[step_value_setting(i)] = pattern[i];
        }
        return s;
    }
    case 9: {
        auto s = default_modulator_settings(ModType::step);
        put(s, StepSetting::count, static_cast<float>(StepCount::eight));
        put(s, StepSetting::length, 1.0f);
        put(s, StepSetting::retrigger, static_cast<float>(StepRetrigger::scene));
        for (std::size_t i = 0; i < 8; ++i) {
            s.values[step_value_setting(i)] = static_cast<float>(i) / 7.0f;
        }
        return s;
    }
    case 10: {
        auto s = default_modulator_settings(ModType::macro);
        put(s, MacroSetting::value, 0.62f);
        return s;
    }
    case 11: {
        auto s = default_modulator_settings(ModType::macro);
        put(s, MacroSetting::value, 0.25f);
        put(s, MacroSetting::smoothing_ms, 1500.0f);
        s.on = false;
        return s;
    }
    case 12: {
        auto s = lfo(LfoShape::triangle, lfo_default_division);
        put(s, LfoSetting::rate_mode, static_cast<float>(LfoRateMode::free));
        put(s, LfoSetting::free_hz, 0.5f);
        put(s, LfoSetting::retrigger, static_cast<float>(LfoRetrigger::scene));
        return s;
    }
    case 13: return lfo(LfoShape::saw, 6, LfoFeel::dotted);
    case 14: {
        auto s = default_modulator_settings(ModType::random);
        put(s, RandomSetting::seed, 1234.0f);
        return s;
    }
    case 15: {
        auto s = default_modulator_settings(ModType::macro);
        put(s, MacroSetting::value, 0.8f);
        put(s, MacroSetting::smoothing_ms, 0.0f);
        return s;
    }
    default: break;
    }
    return {};
}

} // namespace

std::optional<ModulatorsDemo> parse_modulators_demo(std::string_view name)
{
    ModulatorsDemo d;
    d.name = std::string(name);
    // The editor (issue #121): the bank with a type selected.
    const bool scene = name == "scene" || name == "scene-page2" || name == "scene-none"; // issue #259
    const bool gate = name == "gate" || name == "gate-step"; // issue #299
    const bool lengths = name == "lengths" || name == "lengths-random" || name == "lengths-step" ||
                         name == "lengths-targets" || name == "lengths-assign"; // issue #301
    const bool editor = name == "lfo" || name == "random" || name == "macro" || name == "macro-op" || name == "env" ||
                        name == "note" ||
                        name == "step" || name == "targets" || name == "targets-step" || name == "targets-end" ||
                        name.starts_with("assign") || name.starts_with("brackets") || scene || gate || lengths;
    const bool bank = editor || name == "bank" || name == "page2" || name == "full" || name == "off";
    if (!bank && name != "empty") {
        return std::nullopt;
    }
    if (bank) {
        const std::size_t typed = name == "full" || name == "brackets-busy" ? 16 : 12;
        for (std::size_t m = 0; m < typed; ++m) {
            d.bank[m] = bank_demo_slot(m);
            if (name == "off") {
                d.bank[m].on = false;
            }
        }
        // Target counts: M1 3, M2 1, M3 2, M4 1, M5 1, M7 2, M9 4, M11 2.
        using engine::ChannelParam;
        const std::array<std::pair<std::size_t, std::size_t>, 8> counts{
            {{0, 3}, {1, 1}, {2, 2}, {3, 1}, {4, 1}, {6, 2}, {8, 4}, {10, 2}}};
        for (const auto& [m, n] : counts) {
            for (std::size_t k = 0; k < n; ++k) {
                engine::ModAssignment a;
                a.modulator = static_cast<std::uint8_t>(m);
                a.target = engine::channel_address(k, static_cast<ChannelParam>((m + k) % engine::channel_param_count));
                set_mod_range(a, engine::default_mod_range(d.bank[m].type));
                d.assignments.push_back(a);
            }
        }
    }
    if (gate) {
        // Issue #299: M1 passes between 30 and 70%; M9 (STEP) and M11
        // (MACRO) switch at 50%.
        for (const std::size_t m : {std::size_t{0}, std::size_t{8}, std::size_t{10}}) {
            put(d.bank[m], engine::GateSetting::on, 1.0f);
        }
        put(d.bank[0], engine::GateSetting::low, 0.3f);
        put(d.bank[0], engine::GateSetting::high, 0.7f);
        d.gate = name == "gate";
        d.selected = d.gate ? 0 : 8;
    }
    if (lengths) {
        // Issue #301: M11 (MACRO 62%) on the three synced lengths, and on the
        // Rate M1 doesn't use (it is synced).
        d.assignments.clear();
        const auto add = [&](std::size_t m, std::size_t setting, float to) {
            engine::ModAssignment a;
            a.modulator = 10;
            a.target = engine::modulator_setting_address(m, setting);
            a.to = to;
            d.assignments.push_back(a);
        };
        put(d.bank[8], engine::StepSetting::length, 1.0f); // 1/8, so its fill shows
        add(1, engine::modulator_length_setting(ModType::lfo), 0.40f);
        add(0, static_cast<std::size_t>(engine::LfoSetting::free_hz), 0.25f);
        add(6, engine::modulator_length_setting(ModType::random), 1.0f);
        add(8, engine::modulator_length_setting(ModType::step), 0.90f);
        d.assignments.back().from = -0.5f; // past both ends: MIN and MAX
        d.targets = name == "lengths-targets"; // the TARGETS toggle open at 1280 x 220
        d.selected = name == "lengths" ? 1 : name == "lengths-random" ? 6 : d.targets ? 10 : 8;
        if (name == "lengths-assign") {
            d.assign = 10;
        }
    }
    if (name == "targets" || name == "targets-step" || name == "targets-end") {
        // The target list (issue #124): M1 (LFO, BI) or M9 (STEP, UNI) with
        // targets in every domain, after the bank's: an FX slot and a MIDI FX
        // slot filled (T05 FX2 DISTORTION, T03 MFX1 ARP), an empty slot, a
        // choice, SEL, inverted ranges (ADR 0188: one-sided, lopsided too).
        d.targets = true; // also opens the TARGETS toggle (1280 x 220)
        const std::size_t m = name == "targets-step" ? 8 : 0;
        d.target_first = name == "targets-end" ? 99 : 0; // clamped to the last rows
        const auto add = [&](const engine::ModAddress& t, float reach, bool sel = false,
                             std::optional<engine::ModRange> range = std::nullopt) {
            engine::ModAssignment a;
            a.modulator = static_cast<std::uint8_t>(m);
            a.target = t;
            set_mod_range(a, range.value_or(mod_range_reaching(d.bank[m].type, reach)));
            a.follow_selected = sel;
            d.assignments.push_back(a);
        };
        using engine::SoundParam;
        add(engine::sound_address(1, SoundParam::cutoff), 0.0f, false, engine::ModRange{-0.10f, 0.40f});
        add(engine::track_fx_address(4, 1, engine::DistortionEffect::drive), 0.25f);
        add(engine::master_address(engine::master_level_slot, 0), -0.30f);
        add(engine::modulator_setting_address(10, static_cast<std::size_t>(engine::MacroSetting::value)), 0.0f, false,
            engine::ModRange{0.0f, 0.50f});
        add(engine::track_comp_address(3, static_cast<std::size_t>(engine::CompParam::threshold)), -0.20f, true);
        // Issue #221: the returns went; the master COMP's Ratio in their place.
        add(engine::master_address(engine::master_comp_slot, static_cast<std::size_t>(engine::CompParam::ratio)), 0.35f);
        add(engine::midi_fx_address(2, 0, engine::ArpMidiEffect::gate), 0.60f);
        add(engine::track_fx_address(6, 2, engine::DistortionEffect::drive), 0.25f); // T07 FX3: an empty slot
        add(engine::track_fx_address(4, 1, engine::DistortionEffect::type), 0.15f);  // a choice: ignored
        add(engine::master_address(engine::master_comp_slot, static_cast<std::size_t>(engine::CompParam::makeup)), -0.45f);
        add(engine::master_address(engine::master_limit_slot, static_cast<std::size_t>(engine::LimitParam::ceiling)),
            0.10f);
    }
    // Brackets on the targets (issue #126): the bank's own assignments
    // replaced by these.
    if (name.starts_with("brackets")) {
        d.assignments.clear();
        const auto add = [&](std::size_t m, const engine::ModAddress& t, float depth) {
            engine::ModAssignment a;
            a.modulator = static_cast<std::uint8_t>(m);
            a.target = t;
            set_mod_range(a, mod_range_reaching(d.bank[m].type, depth));
            d.assignments.push_back(a);
        };
        using engine::ChannelParam;
        using engine::channel_address;
        using engine::track_fx_address;
        constexpr auto mix = engine::track_fx_mix_param;
        if (name == "brackets") {
            // TRACK FX (with --demo-track-fx=n4): two on Drive, MAX on the
            // filter's Cutoff, an off ENV dashed on Depth, four on FX3's Mix
            // (three drawn, "M1+3"), MIN on Level, Pan and COMP's Thresh.
            d.assign_tab = Tab::track_fx;
            add(0, track_fx_address(0, 1, engine::DistortionEffect::drive), 0.30f);
            add(6, track_fx_address(0, 1, engine::DistortionEffect::drive), 0.15f);
            add(2, track_fx_address(0, 3, engine::FilterEffect::cutoff), 0.60f);
            add(3, track_fx_address(0, 0, engine::TremoloEffect::depth), 0.30f);
            for (const std::size_t m : {0u, 1u, 8u, 10u}) {
                add(m, track_fx_address(0, 2, mix), 0.20f);
            }
            add(4, channel_address(0, ChannelParam::level), -1.0f);
            add(11, channel_address(0, ChannelParam::level), 0.20f); // M12: off
            add(1, channel_address(0, ChannelParam::pan), 0.40f);
            add(5, engine::track_comp_address(0, static_cast<std::size_t>(engine::CompParam::threshold)), 0.50f);
        } else if (name == "brackets-shape") {
            // SHAPE (with --demo-shape): T01's filter and envelope.
            d.selected = 2;
            using engine::SoundParam;
            add(0, engine::sound_address(0, SoundParam::cutoff), 0.25f);
            add(2, engine::sound_address(0, SoundParam::resonance), 0.80f);
            add(6, engine::sound_address(0, SoundParam::attack), 0.30f);
            add(3, engine::sound_address(0, SoundParam::release), 0.40f); // off
            add(1, engine::sound_address(0, SoundParam::cutoff), 0.15f);
            add(10, engine::sound_address(0, SoundParam::sustain), -0.50f);
        } else if (name == "brackets-master") {
            // MASTER: COMP, LIMIT, the master Level (the returns went, issue #221).
            d.assign_tab = Tab::master;
            const auto comp = [](engine::CompParam p) {
                return engine::master_address(engine::master_comp_slot, static_cast<std::size_t>(p));
            };
            add(0, comp(engine::CompParam::threshold), 0.35f);
            add(2, comp(engine::CompParam::ratio), 0.80f);
            add(6, comp(engine::CompParam::release), 0.25f);
            add(3, comp(engine::CompParam::attack), 0.30f); // off
            add(1, engine::master_address(engine::master_level_slot, 0), -0.30f);
            add(10, engine::master_address(engine::master_limit_slot,
                                           static_cast<std::size_t>(engine::LimitParam::ceiling)),
                0.20f);
        } else if (name == "brackets-busy") {
            // The frame budget's case: all 16 typed, each on four of T01's
            // TRACK FX and channel targets (with --demo-track-fx=n4).
            d.assign_tab = Tab::track_fx;
            const std::array<engine::ModAddress, 17> targets{
                track_fx_address(0, 0, engine::TremoloEffect::depth),
                track_fx_address(0, 0, engine::TremoloEffect::stereo_phase),
                track_fx_address(0, 0, mix),
                track_fx_address(0, 1, engine::DistortionEffect::drive),
                track_fx_address(0, 1, engine::DistortionEffect::tone),
                track_fx_address(0, 1, engine::DistortionEffect::output),
                track_fx_address(0, 1, mix),
                track_fx_address(0, 2, engine::BitcrusherEffect::bits),
                track_fx_address(0, 2, engine::BitcrusherEffect::downsample),
                track_fx_address(0, 2, mix),
                track_fx_address(0, 3, engine::FilterEffect::cutoff),
                track_fx_address(0, 3, engine::FilterEffect::reso),
                track_fx_address(0, 3, mix),
                channel_address(0, ChannelParam::level),
                channel_address(0, ChannelParam::pan),
                engine::track_comp_address(0, static_cast<std::size_t>(engine::CompParam::threshold)),
                engine::track_comp_address(0, static_cast<std::size_t>(engine::CompParam::ratio)),
            };
            for (std::size_t m = 0; m < engine::modulator_count; ++m) {
                for (std::size_t k = 0; k < 4; ++k) {
                    add(m, targets[(m + k * 5) % targets.size()], (k % 2 == 0 ? 0.1f : -0.1f) * static_cast<float>(1 + k));
                }
            }
        } else {
            return std::nullopt;
        }
    }
    // Assign mode (issue #125).
    if (name.starts_with("assign")) {
        const auto add = [&](std::size_t m, const engine::ModAddress& t, float depth) {
            engine::ModAssignment a;
            a.modulator = static_cast<std::uint8_t>(m);
            a.target = t;
            set_mod_range(a, mod_range_reaching(d.bank[m].type, depth));
            d.assignments.push_back(a);
        };
        if (name == "assign") {
            d.assign = 0; // M1 (LFO) assigning; M3's ENV knobs outlined
            d.selected = 2;
            add(0, engine::modulator_setting_address(2, static_cast<std::size_t>(engine::EnvSetting::attack_ms)), 0.40f);
            add(0, engine::modulator_setting_address(2, static_cast<std::size_t>(engine::EnvSetting::sustain)), -0.25f);
        } else if (name == "assign-fx") {
            d.assign = 0;
            d.assign_tab = Tab::track_fx;
            add(0, engine::track_fx_address(0, 1, engine::DistortionEffect::drive), -0.40f);
            add(0, engine::track_fx_address(0, 3, engine::FilterEffect::cutoff), 0.60f);
        } else if (name == "assign-shape") {
            d.assign = 2; // M3 (ENV) on SHAPE, the tab beside it
            d.selected = 2;
            add(2, engine::sound_address(0, engine::SoundParam::cutoff), 0.60f);
        } else if (name == "assign-master") {
            d.assign = 0;
            d.assign_tab = Tab::master;
            add(0, engine::master_address(engine::master_comp_slot, static_cast<std::size_t>(engine::CompParam::threshold)),
                0.35f);
        } else {
            return std::nullopt;
        }
    } else if (name == "targets" || name == "targets-end") {
        d.selected = 0; // M1: LFO SINE, 14 targets
    } else if (name == "targets-step") {
        d.selected = 8; // M9: STEP, 15 targets
    } else if (name == "macro-op") {
        // Issue #441: M11 (MACRO) is M2 (LFO S&H) x INV M3 (ENV): a duck.
        d.selected = 10;
        put(d.bank[10], engine::MacroSetting::a, engine::macro_a_of(1));
        put(d.bank[10], engine::MacroSetting::b, engine::macro_b_of(2));
        put(d.bank[10], engine::MacroSetting::b_inv, 1.0f);
    } else if (name == "page2" || name == "macro") {
        d.selected = 10; // M11: MACRO 62%
    } else if (name == "lfo") {
        d.selected = 1; // M2: S&H 1/8T, NOTE T02
    } else if (name == "random") {
        d.selected = 6; // M7: 1/16, SEED 42
    } else if (name == "env") {
        d.selected = 2; // M3: ENV, ADSR on NOTE T01
    } else if (name == "note") {
        d.selected = 5; // M6: NOTE, PITCH C1-C5, SEL, FALL (issue #122)
    } else if (name == "step") {
        d.selected = 8; // M9: STEP, 16 steps of 1/16, a pattern (issue #123)
    } else if (scene) {
        // Issue #259: M13 a SCENE (DEFAULT 30%, SMOOTH 250 ms) over 10
        // scenes, six of them set; 03 CHORUS (or 09 BRIDGE, or none) current.
        d.selected = 12;
        auto s = engine::default_modulator_settings(ModType::scene);
        put(s, engine::SceneModSetting::default_value, 0.3f);
        put(s, engine::SceneModSetting::smooth_ms, 250.0f);
        d.bank[12] = s;
        d.scenes = {"INTRO", "VERSE", "CHORUS", "BREAK", "DROP", "VERSE 2", "CHORUS 2", "OUTRO", "BRIDGE", "END"};
        d.scene_values = {{0, 0.1f}, {1, 0.45f}, {2, 0.9f}, {4, 1.0f}, {6, 0.75f}, {8, 0.6f}};
        if (name == "scene") {
            d.scene_now = 2;
        } else if (name == "scene-page2") {
            d.scene_now = 8;
        }
    }
    d.page = d.selected / mods::page_size;
    d.outputs = bank;
    return d;
}

void demo_modulators_setup(ViewModel& model, const ModulatorsDemo& demo)
{
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        if (demo.bank[m].type != ModType::none) {
            (void)model.set_modulator(m, demo.bank[m]);
        }
    }
    if (demo.targets) {
        (void)model.set_track_fx(4, 1, engine::EffectType::distortion); // T05 FX2 (issue #124)
        (void)model.add_midi_fx(2, engine::MidiFxType::arp);            // T03 MFX1
    }
    for (const auto& a : demo.assignments) {
        (void)model.assign_modulation(a);
    }
    // Issue #259: the scenes, and the selected SCENE's values by position.
    std::vector<engine::SceneId> ids;
    for (const auto& n : demo.scenes) {
        engine::SceneContents c;
        c.name = n;
        ids.push_back(model.create_scene(std::move(c)));
    }
    for (const auto& [pos, value] : demo.scene_values) {
        if (pos < ids.size() && ids[pos] != engine::no_scene) {
            (void)model.set_modulator_scene_value(demo.selected, ids[pos], value);
        }
    }
}

void demo_scene_overlay(ViewModel::ModulatorsView& view, const ViewModel::ScenesView& scenes, const ModulatorsDemo& demo)
{
    view.scene = demo.scene_now && *demo.scene_now < scenes.scenes.size() ? scenes.scenes[*demo.scene_now].id
                                                                         : engine::no_scene;
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        const auto& s = view.settings[m];
        if (s.type != ModType::scene) {
            continue;
        }
        float out = get(s, engine::SceneModSetting::default_value);
        for (const auto& v : view.scene_values[m]) {
            if (v.scene == view.scene) {
                out = v.value;
            }
        }
        view.output[m] = mod_gated(s, out);
    }
}

namespace {

// A type's output, before the GATE.
float demo_type_output(const ModulatorSettings& s, std::size_t modulator, double now_ms, double bpm)
{
    using namespace engine;
    const double beat = now_ms / 1000.0 * std::max(1.0, bpm) / 60.0;
    switch (s.type) {
    case ModType::none: return 0.0f;
    case ModType::lfo: {
        double cycles = 0.0;
        if (choice(s, LfoSetting::rate_mode) == static_cast<int>(LfoRateMode::free)) {
            cycles = now_ms / 1000.0 * static_cast<double>(get(s, LfoSetting::free_hz));
        } else {
            const auto div = static_cast<std::size_t>(std::clamp(choice(s, LfoSetting::division), 0, 8));
            cycles = beat / lfo_cycle_beats(div, static_cast<LfoFeel>(std::clamp(choice(s, LfoSetting::feel), 0, 2)), 4);
        }
        cycles += static_cast<double>(get(s, LfoSetting::phase_deg)) / 360.0;
        return lfo_value(static_cast<LfoShape>(std::clamp(choice(s, LfoSetting::shape), 0, 4)), cycles,
                         static_cast<std::uint32_t>(modulator));
    }
    case ModType::env: {
        // A note (or the grid) every beat: up in 5%, down to the sustain, released at half.
        const double p = beat - std::floor(beat);
        const bool ad = choice(s, EnvSetting::mode) == static_cast<int>(EnvMode::ad);
        const double sus = ad ? 0.0 : static_cast<double>(get(s, EnvSetting::sustain));
        if (p < 0.05) {
            return static_cast<float>(p / 0.05);
        }
        if (p < 0.5 || ad) {
            return static_cast<float>(sus + (1.0 - sus) * std::exp(-(p - 0.05) * 9.0));
        }
        return static_cast<float>(sus * std::exp(-(p - 0.5) * 9.0));
    }
    case ModType::note: {
        // A new note every half beat.
        const auto k = static_cast<std::int64_t>(std::floor(beat * 2.0));
        return random_value(3, modulator, k);
    }
    case ModType::random: {
        const bool note = choice(s, RandomSetting::trigger) == static_cast<int>(RandomTrigger::note);
        const double period =
            note ? 0.5 : random_grid_beats(static_cast<std::size_t>(std::clamp(choice(s, RandomSetting::division), 0, 4)), 4);
        return random_value(static_cast<std::uint32_t>(std::max(0, choice(s, RandomSetting::seed))), modulator,
                            static_cast<std::int64_t>(std::floor(beat / period)));
    }
    case ModType::step: {
        const int k = demo_modulator_step(s, now_ms, bpm);
        return s.values[step_value_setting(static_cast<std::size_t>(std::max(0, k)))];
    }
    case ModType::macro: return get(s, MacroSetting::value);
    case ModType::scene: return get(s, SceneModSetting::default_value); // demo_scene_overlay: the current scene's
    }
    return 0.0f;
}

} // namespace

float demo_modulator_output(const ModulatorSettings& s, std::size_t modulator, double now_ms, double bpm)
{
    return mod_gated(s, demo_type_output(s, modulator, now_ms, bpm)); // issue #299
}

namespace {

// Issue #441: a MACRO with inputs from the bank's demo outputs (a loop of
// MACROs stops 16 deep).
float demo_bank_output(std::span<const ModulatorSettings, engine::modulator_count> bank, std::size_t m,
                       double now_ms, double bpm, std::size_t depth)
{
    using engine::MacroInput;
    using engine::MacroSetting;
    const ModulatorSettings& s = bank[m];
    if (s.type != ModType::macro || depth >= engine::modulator_count) {
        return demo_modulator_output(s, m, now_ms, bpm);
    }
    const MacroInput a = engine::macro_input_a(s.values, m);
    const MacroInput b = engine::macro_input_b(s.values, m);
    const auto read = [&](const MacroInput& in, bool& bi) {
        if (in.kind != MacroInput::Kind::modulator) {
            bi = false;
            return get(s, MacroSetting::value);
        }
        bi = engine::mod_output_bipolar(bank, in.modulator);
        const ModulatorSettings& x = bank[in.modulator];
        if (x.type == ModType::none || !x.on) {
            return bi ? 0.5f : 0.0f;
        }
        return demo_bank_output(bank, in.modulator, now_ms, bpm, depth + 1);
    };
    bool a_bi = false;
    bool b_bi = false;
    const float va = read(a, a_bi);
    const bool has_b = b.kind != MacroInput::Kind::none;
    const float vb = has_b ? read(b, b_bi) : 0.0f;
    bool bi = false;
    const auto op = static_cast<engine::MacroOp>(std::clamp(choice(s, MacroSetting::op), 0, 5));
    return mod_gated(s, engine::macro_combine(va, a_bi, choice(s, MacroSetting::a_inv) != 0, has_b, vb, b_bi,
                                              choice(s, MacroSetting::b_inv) != 0, op, bi));
}

} // namespace

float demo_modulator_output(std::span<const ModulatorSettings, engine::modulator_count> bank, std::size_t modulator,
                            double now_ms, double bpm)
{
    return modulator < engine::modulator_count ? demo_bank_output(bank, modulator, now_ms, bpm, 0) : 0.0f;
}

int demo_modulator_step(const ModulatorSettings& s, double now_ms, double bpm)
{
    using namespace engine;
    if (s.type != ModType::step) {
        return -1;
    }
    const double beat = now_ms / 1000.0 * std::max(1.0, bpm) / 60.0;
    const auto count = static_cast<std::int64_t>(ui::step_count_of(s));
    const double len = step_length_beats(static_cast<std::size_t>(std::clamp(choice(s, StepSetting::length), 0, 4)),
                                         static_cast<LfoFeel>(std::clamp(choice(s, StepSetting::feel), 0, 2)), 4);
    return static_cast<int>(static_cast<std::int64_t>(std::floor(beat / len)) % count);
}

} // namespace pun::ui
