#include <pun/ui/modulators.hpp>

#include <pun/engine/mod_params.hpp>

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
    }
    return L;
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
    selected_ = std::min(modulator, engine::modulator_count - 1);
    page_ = selected_ / mods::page_size;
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
// MIDI learn

std::string mod_action_name(const ModAction& a)
{
    if (a.kind == ModAction::Kind::page) {
        return std::string(prefix) + "page";
    }
    char b[32];
    static constexpr std::array<std::string_view, 3> kinds{"on", "select", "asn"};
    std::snprintf(b, sizeof b, "m%02u_", static_cast<unsigned>(a.modulator + 1));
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
    } else {
        return std::nullopt;
    }
    return a;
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
    }
    return false;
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
    const bool bank = name == "bank" || name == "page2" || name == "full" || name == "off";
    if (!bank && name != "empty") {
        return std::nullopt;
    }
    if (bank) {
        const std::size_t typed = name == "full" ? 16 : 12;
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
                a.target = engine::channel_address(k, static_cast<ChannelParam>((m + k) % 4));
                a.depth = 0.25f;
                a.polarity = engine::default_polarity(d.bank[m].type);
                d.assignments.push_back(a);
            }
        }
    }
    if (name == "page2") {
        d.selected = 10;
        d.page = 1;
    }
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
        const auto count = step_count_of(static_cast<StepCount>(std::clamp(choice(s, StepSetting::count), 0, 2)));
        const double len = step_length_beats(static_cast<std::size_t>(std::clamp(choice(s, StepSetting::length), 0, 4)), 4);
        const auto k = static_cast<std::size_t>(static_cast<std::int64_t>(std::floor(beat / len)) % static_cast<std::int64_t>(count));
        return s.values[step_value_setting(k)];
    }
    case ModType::macro: return get(s, MacroSetting::value);
    }
    return 0.0f;
}

} // namespace pun::ui
