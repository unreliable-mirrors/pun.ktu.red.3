// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/modulators.hpp>

#include <pun/engine/mod_params.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/master_limiter.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/track_compressor.hpp>
#include <pun/ui/note_name.hpp>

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
    std::string r(pick(lfo_divisions, choice(s, LfoSetting::division)));
    const int feel = choice(s, LfoSetting::feel);
    if (feel == static_cast<int>(engine::LfoFeel::triplet)) {
        r += r.find(' ') != std::string::npos ? " T" : "T";
    } else if (feel == static_cast<int>(engine::LfoFeel::dotted)) {
        r += r.find(' ') != std::string::npos ? " D" : "D";
    }
    return r;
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
        const auto count = engine::step_count_of(static_cast<engine::StepCount>(std::clamp(choice(s, StepSetting::count), 0, 2)));
        const bool scene = choice(s, StepSetting::retrigger) == static_cast<int>(engine::StepRetrigger::scene);
        return join({std::to_string(count) + " STEPS", std::string(pick(grid_names, choice(s, StepSetting::length))),
                     scene ? "SCENE" : ""});
    }
    case ModType::macro: {
        using engine::MacroSetting;
        return join({std::to_string(static_cast<int>(std::lround(get(s, MacroSetting::value) * 100.0f))) + "%",
                     ms_text(get(s, MacroSetting::smoothing_ms))});
    }
    }
    return {};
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
    if (L.clear.x - ed_gap - sx >= ed_summary_min) {
        L.summary = {sx, E.y, L.clear.x - ed_gap - sx, ed_head_h};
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
    if (type != ModType::step) {
        return layout_mod_editor(E, height, mod_type_columns(type));
    }
    // The header as for every type; the body: [scope] controls grid [targets].
    ModEditorLayout L = layout_mod_editor(E, height, step_cols);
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
    int cw = ctl_w;
    int block_w = step_cols * cw + (step_cols - 1) * ctl_gap;
    const int rest = E.w - block_w - ed_gap; // the grid, and the scope and the list where they fit
    L.targets = {};
    L.scope = {};
    int x = E.x;
    int grid_w = 0;
    bool beside = false; // the list beside the grid
    if (rest >= scope_min_w + ed_gap + step_grid_min_w + ed_gap + targets_min_w) {
        // Wide (1920): the grid at most 16 x 32 px, the scope and the list share the rest.
        grid_w = std::clamp(rest - 2 * ed_gap - 2 * targets_min_w, step_grid_min_w, step_grid_max_w);
        const int left = rest - grid_w - 2 * ed_gap;
        // The list keeps 280 px (issue #124: its rows' slider beside BI, SEL
        // and the bin); the scope takes the rest (120 px at 1920).
        const int sw = std::clamp(left - targets_step_w, scope_min_w, scope_max_w);
        L.scope = {E.x, by, sw, grown ? bh : ch};
        x = L.scope.right() + ed_gap;
        beside = true;
    } else {
        // Narrow (1280): no scope; the columns narrow so the grid keeps 20 px steps.
        if (rest < step_grid_min_w) {
            cw = std::max(step_ctl_min_w, (E.w - ed_gap - step_grid_min_w - (step_cols - 1) * ctl_gap) / step_cols);
            block_w = step_cols * cw + (step_cols - 1) * ctl_gap;
        }
        grid_w = std::min(E.w - block_w - ed_gap, step_grid_max_w);
    }
    L.controls = {x, by, block_w, ch};
    const int knob_y = L.controls.y + choice_h + ctl_gap;
    for (int i = 0; i < ctl_cols_max; ++i) {
        L.choice[static_cast<std::size_t>(i)] = {};
        L.knob[static_cast<std::size_t>(i)] = {};
    }
    for (int i = 0; i < step_cols; ++i) {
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

std::size_t step_count_of(const ModulatorSettings& s) noexcept
{
    using engine::StepSetting;
    return engine::step_count_of(static_cast<engine::StepCount>(std::clamp(choice(s, StepSetting::count), 0, 2)));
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
    const std::size_t every = count >= 16 ? 4 : count >= 8 ? 2 : 1;
    return step % every == 0;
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

void ModulatorsUi::page_targets(std::size_t count, std::size_t fit) noexcept
{
    if (fit == 0 || count <= fit) {
        target_first_ = 0;
        return;
    }
    const std::size_t last = count - fit;
    target_first_ = target_first_ >= last ? 0 : std::min(target_first_ + fit, last);
}

bool tap_modulator(ViewModel& model, ModulatorsUi& ui, std::size_t modulator, ModZone zone)
{
    if (modulator >= engine::modulator_count) {
        return false;
    }
    ui.select(modulator);
    const auto& s = model.modulators().settings[modulator];
    if (s.type == ModType::none) {
        return model.set_modulator(modulator, new_modulator_settings()); // + M3: an LFO (#121 picks the type)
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
constexpr std::array<ModCtl, 2> macro_knobs{ModCtl::macro_value, ModCtl::macro_smoothing};
constexpr std::array<ModCtl, 3> env_choices{ModCtl::env_mode, ModCtl::env_trigger, ModCtl::env_every};
constexpr std::array<ModCtl, 6> env_knobs{ModCtl::env_track,   ModCtl::env_attack,  ModCtl::env_decay,
                                          ModCtl::env_sustain, ModCtl::env_release, ModCtl::env_velocity};
constexpr std::array<ModCtl, 4> env_top{ModCtl::env_mode, ModCtl::env_trigger, ModCtl::env_every, ModCtl::env_track};
constexpr std::array<ModCtl, 5> env_bottom{ModCtl::env_attack, ModCtl::env_decay, ModCtl::env_sustain,
                                           ModCtl::env_release, ModCtl::env_velocity};
constexpr std::array<ModCtl, 2> note_choices{ModCtl::note_source, ModCtl::note_release};
constexpr std::array<ModCtl, 4> note_knobs{ModCtl::note_low, ModCtl::note_high, ModCtl::note_glide,
                                           ModCtl::note_track};
constexpr std::array<ModCtl, 3> step_choices{ModCtl::step_count, ModCtl::step_length, ModCtl::step_retrigger};
constexpr std::array<ModCtl, 1> step_knobs{ModCtl::step_glide};
constexpr std::array<ModCtl, 2> step_top{ModCtl::step_count, ModCtl::step_length};
constexpr std::array<ModCtl, 2> step_bottom{ModCtl::step_glide, ModCtl::step_retrigger};

constexpr std::array<std::string_view, 5> shape_choices{"SINE", "TRI", "SAW", "SQUARE", "S&H"};
constexpr std::array<std::string_view, 2> rate_mode_choices{"SYNC", "FREE"};
constexpr std::array<std::string_view, 3> feel_choices{"STRAIGHT", "TRIPLET", "DOTTED"};
constexpr std::array<std::string_view, 3> retrigger_choices{"FREE", "NOTE", "SCENE"};
constexpr std::array<std::string_view, 2> trigger_choices{"NOTE", "GRID"};
constexpr std::array<std::string_view, 2> env_mode_choices{"ADSR", "AD"};
constexpr std::array<std::string_view, 3> env_every_choices{"1/4", "1/2", "1 BAR"};
constexpr std::array<std::string_view, 4> note_source_choices{"VELOCITY", "PITCH", "NOTE NUMBER", "AFTERTOUCH"};
constexpr std::array<std::string_view, 2> note_release_choices{"HOLD", "FALL"};
constexpr std::array<std::string_view, 3> step_count_choices{"4", "8", "16"};
constexpr std::array<std::string_view, 2> step_retrigger_choices{"FREE", "SCENE"};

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
    if (ctl <= ModCtl::macro_smoothing) {
        return ModType::macro;
    }
    if (ctl <= ModCtl::env_velocity) {
        return ModType::env;
    }
    if (ctl <= ModCtl::note_track) {
        return ModType::note;
    }
    return ctl < ModCtl::count ? ModType::step : ModType::none;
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
    case ModCtl::step_retrigger: return true;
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
    case ModCtl::step_glide: return "step_glide";
    case ModCtl::step_retrigger: return "step_retrigger";
    case ModCtl::count: break;
    }
    return "";
}

std::string_view mod_ctl_label(ModCtl ctl) noexcept
{
    switch (ctl) {
    case ModCtl::lfo_shape: return "Shape";
    case ModCtl::lfo_rate_mode: return "Rate Mode";
    case ModCtl::lfo_feel: return "Feel";
    case ModCtl::lfo_retrigger: return "Retrig";
    case ModCtl::lfo_rate: return "Rate";
    case ModCtl::lfo_phase: return "Phase";
    case ModCtl::lfo_track:
    case ModCtl::random_track: return "Track";
    case ModCtl::random_trigger: return "Trigger";
    case ModCtl::random_division: return "Every";
    case ModCtl::random_seed: return "Seed";
    case ModCtl::random_smoothing:
    case ModCtl::macro_smoothing: return "Smooth";
    case ModCtl::macro_value: return "Value";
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
    case ModCtl::note_low: return "Low";
    case ModCtl::note_high: return "High";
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
    return {mod_type_choices(type), mod_type_knobs(type)};
}

int mod_type_columns(ModType type) noexcept
{
    return type == ModType::env ? mods::ctl_cols_max : type == ModType::step ? mods::step_cols : mods::ctl_cols;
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
    case ModCtl::step_glide: return at(StepSetting::glide_ms);
    case ModCtl::step_retrigger: return at(StepSetting::retrigger);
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
    default: return false;
    }
}

std::span<const std::string_view> mod_ctl_choices(ModCtl ctl) noexcept
{
    switch (ctl) {
    case ModCtl::lfo_shape: return shape_choices;
    case ModCtl::lfo_rate_mode: return rate_mode_choices;
    case ModCtl::lfo_feel: return feel_choices;
    case ModCtl::lfo_retrigger: return retrigger_choices;
    case ModCtl::random_trigger:
    case ModCtl::env_trigger: return trigger_choices;
    case ModCtl::env_mode: return env_mode_choices;
    case ModCtl::env_every: return env_every_choices;
    case ModCtl::note_source: return note_source_choices;
    case ModCtl::note_release: return note_release_choices;
    case ModCtl::step_count: return step_count_choices;
    case ModCtl::step_length: return grid_names;
    case ModCtl::step_retrigger: return step_retrigger_choices;
    default: return {};
    }
}

int mod_ctl_index(ModCtl ctl, const ModulatorSettings& s) noexcept
{
    const auto n = static_cast<int>(mod_ctl_choices(ctl).size());
    if (n == 0) {
        return 0;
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
    case ModCtl::step_glide: return ValueSpec{0.0f, 1.0f, d, 2, Curve::linear, ""};
    case ModCtl::macro_value:
    case ModCtl::env_sustain:
    case ModCtl::env_velocity: return ValueSpec{0.0f, 100.0f, d, 0, Curve::linear, "%"};
    case ModCtl::note_low:
    case ModCtl::note_high: return ValueSpec{0.0f, engine::note_window_max, d, 0, Curve::linear, ""};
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
    case ModCtl::step_glide: return to_unit(log_spec(ctl), v);
    case ModCtl::macro_value:
    case ModCtl::env_sustain:
    case ModCtl::env_velocity: return v * 100.0f;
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
    case ModCtl::step_glide: return from_unit(log_spec(ctl), value);
    case ModCtl::macro_value:
    case ModCtl::env_sustain:
    case ModCtl::env_velocity: return std::clamp(value / 100.0f, 0.0f, 1.0f);
    case ModCtl::lfo_phase: return std::clamp(value, 0.0f, 360.0f);
    case ModCtl::note_low:
    case ModCtl::note_high: return std::clamp(std::round(value), 0.0f, engine::note_window_max); // whole notes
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
    case ModCtl::step_glide: return ms_text(v);
    case ModCtl::macro_value:
    case ModCtl::env_sustain:
    case ModCtl::env_velocity: return std::to_string(static_cast<int>(std::lround(v * 100.0f))) + "%";
    case ModCtl::note_low:
    case ModCtl::note_high: {
        const int n = static_cast<int>(std::lround(v));
        return note_pitched(s) ? note_name(n) : std::to_string(n); // C3 = 60
    }
    default: break;
    }
    const auto names = mod_ctl_choices(ctl);
    return names.empty() ? std::string() : std::string(pick(names, static_cast<int>(std::lround(v))));
}

bool set_mod_ctl(ViewModel& model, std::size_t modulator, ModCtl ctl, float value)
{
    if (modulator >= engine::modulator_count || ctl >= ModCtl::count) {
        return false;
    }
    const auto& s = model.modulators().settings[modulator];
    if (s.type != mod_ctl_type(ctl)) {
        return false;
    }
    return model.set_modulator_setting(modulator, mod_ctl_setting(ctl, s), mod_ctl_setting_value(ctl, s, value));
}

bool set_mod_choice(ViewModel& model, std::size_t modulator, ModCtl ctl, int index)
{
    if (modulator >= engine::modulator_count || !mod_ctl_is_choice(ctl)) {
        return false;
    }
    const auto& s = model.modulators().settings[modulator];
    const auto n = static_cast<int>(mod_ctl_choices(ctl).size());
    if (s.type != mod_ctl_type(ctl) || index < 0 || index >= n) {
        return false;
    }
    return model.set_modulator_setting(modulator, mod_ctl_setting(ctl, s), static_cast<float>(index));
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
    return model.set_modulator(modulator, mod_type_settings(type, s.type == ModType::none || s.on));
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
// MIDI learn

std::string mod_action_name(const ModAction& a)
{
    if (a.kind == ModAction::Kind::page) {
        return std::string(prefix) + "page";
    }
    if (a.kind == ModAction::Kind::targets) {
        return std::string(prefix) + "targets";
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
                 a->kind == ModAction::Kind::target);
}

std::string mod_panel_id(std::size_t modulator)
{
    char b[16];
    std::snprintf(b, sizeof b, "mod_m%02u", static_cast<unsigned>(modulator + 1));
    return b;
}

KnobPanel mod_knob_panel(std::size_t modulator, const engine::ModulatorSettings& s)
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
    const auto rows = mod_type_rows(s.type);
    row(rows.top);
    if (s.type == ModType::macro) {
        p.add(mod_action_name({ModAction::Kind::pickup, modulator}), KnobControlKind::choice(2)); // its empty top row
    }
    if (s.type == ModType::step) {
        for (std::size_t i = 0; i < step_count_of(s); ++i) {
            p.add(mod_action_name({ModAction::Kind::step, modulator, ModCtl::count, i}));
        }
    }
    row(rows.bottom);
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
    case ModAction::Kind::target: return false; // a value action (perform_mod_target_value)
    case ModAction::Kind::pickup: return false; // the app's (the mapping), ModulatorsComponent::perform
    case ModAction::Kind::type: return false;   // the panel knobs' only (issue #242)
    }
    return false;
}

bool perform_mod_value(ViewModel& model, const ModAction& action, float normal)
{
    if (action.kind == ModAction::Kind::step) {
        return set_mod_step(model, action.modulator, action.step, std::round(std::clamp(normal, 0.0f, 1.0f) * 100.0f) / 100.0f);
    }
    if (action.kind != ModAction::Kind::ctl || action.ctl >= ModCtl::count || mod_ctl_is_choice(action.ctl) ||
        action.modulator >= engine::modulator_count) {
        return false;
    }
    const auto& s = model.modulators().settings[action.modulator];
    if (s.type != mod_ctl_type(action.ctl)) {
        return false;
    }
    return set_mod_ctl(model, action.modulator, action.ctl, from_normal(mod_ctl_spec(action.ctl, s), normal));
}

std::optional<float> mod_knob_normal(const ViewModel& model, const ModAction& action)
{
    if (action.kind == ModAction::Kind::step) {
        return mod_step_value(model, action.modulator, action.step);
    }
    if (action.kind != ModAction::Kind::ctl || action.ctl >= ModCtl::count || mod_ctl_is_choice(action.ctl) ||
        action.modulator >= engine::modulator_count) {
        return std::nullopt;
    }
    const auto& s = model.modulators().settings[action.modulator];
    if (s.type != mod_ctl_type(action.ctl)) {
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
    const bool editor = name == "lfo" || name == "random" || name == "macro" || name == "env" || name == "note" ||
                        name == "step" || name == "targets" || name == "targets-step" || name == "targets-end" ||
                        name.starts_with("assign") || name.starts_with("brackets");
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
}

float demo_modulator_output(const ModulatorSettings& s, std::size_t modulator, double now_ms, double bpm)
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
    }
    return 0.0f;
}

int demo_modulator_step(const ModulatorSettings& s, double now_ms, double bpm)
{
    using namespace engine;
    if (s.type != ModType::step) {
        return -1;
    }
    const double beat = now_ms / 1000.0 * std::max(1.0, bpm) / 60.0;
    const auto count = static_cast<std::int64_t>(ui::step_count_of(s));
    const double len = step_length_beats(static_cast<std::size_t>(std::clamp(choice(s, StepSetting::length), 0, 4)), 4);
    return static_cast<int>(static_cast<std::int64_t>(std::floor(beat / len)) % count);
}

} // namespace pun::ui
