// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/factory_sounds.hpp>

#include <pun/engine/mod_params.hpp>

#include <algorithm>

namespace pun::ui {

namespace {

constexpr std::array<std::string_view, sound_family_count> family_names{"PADS",  "BELLS & KEYS", "BASSES",
                                                                         "LEADS", "TEXTURES",     "INSTRUMENTS"};
constexpr std::array<std::string_view, sound_family_count> family_keys{"pads",  "bells_keys", "basses",
                                                                        "leads", "textures",   "instruments"};

std::size_t family_index(SoundFamily f) noexcept
{
    return std::min(static_cast<std::size_t>(f), sound_family_count - 1);
}

bool per_track(engine::ModDomain domain) noexcept
{
    return engine::mod_domain_layout(domain).per_track;
}

// The setting a note-driven modulator's note_track is (none: the type has none).
std::optional<std::size_t> note_track_setting(engine::ModType type) noexcept
{
    using T = engine::ModType;
    switch (type) {
    case T::lfo: return static_cast<std::size_t>(engine::LfoSetting::note_track);
    case T::env: return static_cast<std::size_t>(engine::EnvSetting::note_track);
    case T::note: return static_cast<std::size_t>(engine::NoteSetting::note_track);
    case T::random: return static_cast<std::size_t>(engine::RandomSetting::note_track);
    case T::step:
    case T::macro:
    case T::scene:
    case T::none: break;
    }
    return std::nullopt;
}

// A sound's modulator as it goes into the bank for `track`.
engine::ModulatorSettings on_track(engine::ModulatorSettings s, std::size_t track) noexcept
{
    if (const auto setting = note_track_setting(s.type)) {
        s.values[*setting] = static_cast<float>(track);
    }
    return s;
}

// A sound's assignment in the bank: its modulator in `slot_of[...]`, a
// per-track target on `track`. None when a modulator it names has no slot.
std::optional<engine::ModAssignment> retarget(engine::ModAssignment a, std::size_t track,
                                              const std::vector<int>& slot_of) noexcept
{
    if (a.modulator >= slot_of.size() || slot_of[a.modulator] < 0) {
        return std::nullopt;
    }
    a.modulator = static_cast<std::uint8_t>(slot_of[a.modulator]);
    if (per_track(a.target.domain)) {
        a.target.track = static_cast<std::uint8_t>(track);
    } else if (a.target.domain == engine::ModDomain::modulator) {
        if (a.target.slot >= slot_of.size() || slot_of[a.target.slot] < 0) {
            return std::nullopt;
        }
        a.target.slot = static_cast<std::uint8_t>(slot_of[a.target.slot]);
    }
    return a;
}

std::string_view wave_word(engine::OscWave w) noexcept
{
    using W = engine::OscWave;
    switch (w) {
    case W::sine: return "SINE";
    case W::triangle: return "TRI";
    case W::saw: return "SAW";
    case W::square: return "SQR";
    case W::noise: return "NOISE";
    case W::none: break;
    }
    return {};
}

std::string_view mod_word(engine::ModType t) noexcept
{
    using T = engine::ModType;
    switch (t) {
    case T::lfo: return "LFO";
    case T::env: return "ENV";
    case T::note: return "NOTE";
    case T::random: return "RANDOM";
    case T::step: return "STEP";
    case T::macro: return "MACRO";
    case T::scene: return "SCENE";
    case T::none: break;
    }
    return "MODULATOR";
}

} // namespace

std::string_view sound_family_name(SoundFamily family) noexcept
{
    return family_names[family_index(family)];
}

std::string_view sound_family_key(SoundFamily family) noexcept
{
    return family_keys[family_index(family)];
}

std::optional<SoundFamily> parse_sound_family(std::string_view key) noexcept
{
    for (std::size_t i = 0; i < sound_family_count; ++i) {
        if (family_keys[i] == key) {
            return sound_families[i];
        }
    }
    return std::nullopt;
}

std::optional<FactorySound> factory_sound_of(std::string name, std::string_view family, const engine::SetState& state,
                                             std::string group)
{
    const auto f = parse_sound_family(family);
    if (!f) {
        return std::nullopt;
    }
    auto s = saved_sound_of(std::move(name), state);
    if (s) {
        s->family = *f;
        s->group = std::move(group);
        s->own = false;
        s->track.tape.on = false; // ADR 0208: tape off (A and B, issue #443)
        s->track.tape_b.on = false;
    }
    return s;
}

std::optional<FactorySound> saved_sound_of(std::string name, const engine::SetState& state)
{
    if (state.tracks.empty()) {
        return std::nullopt;
    }
    const engine::SetTrack& t = state.tracks[0];
    // Issue #245: a keymap (an instruments pack's, an import saved) is a sound too.
    const auto sounds = [](const engine::SetSound& s) { return s.osc.on() || s.audio != nullptr || !s.keymap.empty() || s.speech.on; };
    if (!sounds(t.a) && !sounds(t.b)) {
        return std::nullopt; // no sound
    }
    FactorySound s;
    s.name = std::move(name);
    s.own = true;
    s.track = t;
    if (!state.channels.empty()) {
        s.fx = state.channels[0].fx;
        s.midi_fx = state.channels[0].midi_fx;
    }
    std::vector<int> own(engine::modulator_count, -1);
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        if (state.modulators.slots[m].type != engine::ModType::none) {
            own[m] = static_cast<int>(s.modulators.size());
            s.modulators.push_back(state.modulators.slots[m]);
        }
    }
    for (engine::ModAssignment a : state.modulators.assignments) {
        if (a.modulator >= own.size() || own[a.modulator] < 0) {
            continue;
        }
        if (per_track(a.target.domain) && (a.target.track != 0 || a.follow_selected)) {
            continue; // only the sound's own track
        }
        a.modulator = static_cast<std::uint8_t>(own[a.modulator]);
        if (a.target.domain == engine::ModDomain::modulator) {
            if (a.target.slot >= own.size() || own[a.target.slot] < 0) {
                continue;
            }
            a.target.slot = static_cast<std::uint8_t>(own[a.target.slot]);
        }
        s.assignments.push_back(a);
    }
    return s;
}

std::string factory_sound_tags(const FactorySound& sound)
{
    std::string out;
    const auto add = [&out](std::string_view w) {
        if (!w.empty()) {
            out += out.empty() ? "" : "  ";
            out += w;
        }
    };
    const auto& t = sound.track;
    std::string waves(wave_word(t.a.osc.wave));
    if (t.b.osc.on()) {
        waves += waves.empty() ? "" : "+";
        waves += wave_word(t.b.osc.wave);
    }
    if (t.a.speech.on || t.b.speech.on) { // issue #353
        waves += waves.empty() ? "SPEECH" : "+SPEECH";
    }
    add(waves);
    using F = engine::FilterType;
    add(t.filter.type == F::low_pass    ? "LP"
        : t.filter.type == F::high_pass ? "HP"
        : t.filter.type == F::band_pass ? "BP"
                                        : "");
    if (t.fm.on()) {
        add("FM");
    }
    std::vector<std::string_view> fx_words; // each once (issue #246: the choir's four EQs are one "EQ")
    for (const auto& slot : sound.fx.slots) {
        using E = engine::EffectType;
        const std::string_view w = slot.type == E::distortion   ? "DIST"
                                   : slot.type == E::bitcrusher ? "CRUSH"
                                   : slot.type == E::tremolo    ? "TREM"
                                   : slot.type == E::filter     ? "FILTER"
                                   : slot.type == E::lofi       ? "LO-FI"
                                   : slot.type == E::autopan    ? "PAN"
                                   : slot.type == E::delay      ? "DELAY"
                                   : slot.type == E::reverb     ? "REVERB"
                                   : slot.type == E::eq         ? "EQ"
                                   : slot.type == E::comp       ? "COMP" // issue #257
                                                                : "";
        if (!w.empty() && std::find(fx_words.begin(), fx_words.end(), w) == fx_words.end()) {
            fx_words.push_back(w);
            add(w);
        }
    }
    for (const auto& slot : sound.midi_fx.slots) {
        if (slot.type == engine::MidiFxType::glide) {
            add("GLIDE");
        }
    }
    for (const auto& m : sound.modulators) {
        add(mod_word(m.type));
    }
    return out;
}

SoundPlan plan_factory_sound(const FactorySound& sound, std::size_t track, const TrackSound& base)
{
    SoundPlan p;
    p.sound = base;
    p.sound.track = sound.track;
    if (!sound.own) {
        p.sound.track.tape.on = false; // ADR 0208; a sound of your own keeps its tape (issue #194)
        p.sound.track.tape_b.on = false; // issue #443: B's too
    }
    p.sound.channel.fx = sound.fx;
    p.sound.channel.midi_fx = sound.midi_fx;
    engine::SetModulators& bank = p.sound.modulators;

    std::vector<int> slot_of(sound.modulators.size(), -1);
    std::size_t next = 0;
    std::size_t room = engine::mod_assignment_capacity - std::min(engine::mod_assignment_capacity, bank.assignments.size());
    for (std::size_t i = 0; i < sound.modulators.size(); ++i) {
        while (next < engine::modulator_count && bank.slots[next].type != engine::ModType::none) {
            ++next;
        }
        const auto needs = static_cast<std::size_t>(std::count_if(
            sound.assignments.begin(), sound.assignments.end(),
            [i](const engine::ModAssignment& a) { return a.modulator == i; }));
        if (next >= engine::modulator_count || needs > room) {
            ++p.dropped;
            continue;
        }
        bank.slots[next] = on_track(sound.modulators[i], track);
        slot_of[i] = static_cast<int>(next);
        p.slots.push_back(next);
        room -= needs;
        ++next;
    }
    for (const auto& a : sound.assignments) {
        if (const auto b = retarget(a, track, slot_of)) {
            bank.assignments.push_back(*b);
        }
    }
    return p;
}

std::string modulators_dropped_text(const FactorySound& sound, std::size_t dropped)
{
    std::string what;
    if (dropped == 1 && sound.modulators.size() == 1) {
        what = "ITS " + std::string(mod_word(sound.modulators.front().type));
    } else if (dropped == 1) {
        what = "1 MODULATOR";
    } else {
        what = "ITS " + std::to_string(dropped) + " MODULATORS";
    }
    return "NO FREE MODULATOR: " + sound.name + " LOADED WITHOUT " + what;
}

// ---------------------------------------------------------------------------
// Your own sounds (issue #194)

engine::SetState sound_to_save(const TrackSound& now, std::size_t track)
{
    engine::SetState out;
    out.tracks.push_back(now.track);
    out.channels.push_back(now.channel);
    const auto& bank = now.modulators;
    const auto on_this_track = [track](const engine::ModAssignment& a) {
        return per_track(a.target.domain) && a.target.track == track && !a.follow_selected;
    };
    // The modulators acting on the track, in the bank's order.
    std::vector<bool> keep(engine::modulator_count, false);
    for (const auto& a : bank.assignments) {
        if (a.modulator < engine::modulator_count && bank.slots[a.modulator].type != engine::ModType::none &&
            on_this_track(a)) {
            keep[a.modulator] = true;
        }
    }
    std::vector<int> own(engine::modulator_count, -1);
    std::size_t next = 0;
    for (std::size_t m = 0; m < engine::modulator_count; ++m) {
        if (keep[m]) {
            own[m] = static_cast<int>(next);
            out.modulators.slots[next] = on_track(bank.slots[m], 0);
            ++next;
        }
    }
    for (engine::ModAssignment a : bank.assignments) {
        if (a.modulator >= engine::modulator_count || own[a.modulator] < 0) {
            continue;
        }
        if (on_this_track(a)) {
            a.target.track = 0;
        } else if (a.target.domain == engine::ModDomain::modulator && a.target.slot < engine::modulator_count &&
                   own[a.target.slot] >= 0) {
            a.target.slot = static_cast<std::uint8_t>(own[a.target.slot]);
        } else {
            continue; // another track's, the selected track's or the master's
        }
        a.modulator = static_cast<std::uint8_t>(own[a.modulator]);
        out.modulators.assignments.push_back(a);
    }
    return out;
}

std::string sanitize_sound_name(std::string_view name)
{
    std::string s;
    for (char c : name) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '_' || c == '-' ||
                        c == '.' || c == '#';
        if (ok) {
            s.push_back(c);
        }
    }
    const auto trim = [&s] {
        while (!s.empty() && (s.front() == ' ' || s.front() == '.')) {
            s.erase(s.begin());
        }
        while (!s.empty() && (s.back() == ' ' || s.back() == '.')) {
            s.pop_back();
        }
    };
    trim();
    if (s.size() > saved_name_max) {
        s.resize(saved_name_max);
        trim();
    }
    // Windows' own device names, with or without an extension ("CON.X").
    const std::string stem = s.substr(0, s.find('.'));
    static constexpr std::array<std::string_view, 4> devices{"CON", "PRN", "AUX", "NUL"};
    bool reserved = std::find(devices.begin(), devices.end(), stem) != devices.end();
    if (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '1' && stem[3] <= '9') {
        reserved = true;
    }
    if (reserved) {
        if (s.size() >= saved_name_max) {
            s.resize(saved_name_max - 1);
        }
        s.insert(stem.size(), "_");
    }
    return s;
}

std::filesystem::path saved_sound_path(const std::filesystem::path& folder, std::string_view category,
                                       std::string_view name)
{
    const auto c = sanitize_sound_name(category);
    const auto n = sanitize_sound_name(name);
    if (c.empty() || n.empty()) {
        return {};
    }
    return folder / std::filesystem::path(c) / std::filesystem::path(n + ".punk3sound");
}

std::vector<std::string> sound_categories(const std::filesystem::path& folder)
{
    std::vector<std::string> out;
    std::error_code ec;
    if (folder.empty() || !std::filesystem::is_directory(folder, ec)) {
        return out;
    }
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_directory(e2)) {
            const auto u8 = it->path().filename().u8string();
            out.emplace_back(u8.begin(), u8.end());
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// ---------------------------------------------------------------------------
// The picker

void SoundPicker::set_library(const std::vector<FactorySound>* library) noexcept
{
    library_ = library;
    chosen_.reset();
}

const std::vector<FactorySound>& SoundPicker::library() const noexcept
{
    static const std::vector<FactorySound> none;
    return library_ != nullptr ? *library_ : none;
}

void SoundPicker::open(std::size_t track, TrackSound before, std::string before_name, std::string_view current_name)
{
    open_ = true;
    track_ = track;
    before_ = std::move(before);
    before_name_ = std::move(before_name);
    loaded_ = false;
    chosen_.reset();
    slots_.clear();
    const auto& lib = library();
    for (std::size_t i = 0; i < lib.size(); ++i) {
        if (!current_name.empty() && lib[i].name == current_name) {
            chosen_ = i;
            family_ = lib[i].family;
            mine_ = false;
            pack_.clear(); // issue #253
            // Its modulators, if the bank still holds them as it put them:
            // the picker's own (a next sound takes their slots).
            std::vector<std::size_t> found;
            std::vector<bool> taken(engine::modulator_count, false);
            for (std::size_t k = 0; k < lib[i].modulators.size(); ++k) {
                const auto want = on_track(lib[i].modulators[k], track);
                for (std::size_t m = 0; m < engine::modulator_count; ++m) {
                    if (!taken[m] && before_.modulators.slots[m] == want) {
                        taken[m] = true;
                        found.push_back(m);
                        break;
                    }
                }
            }
            if (found.size() == lib[i].modulators.size()) {
                slots_ = std::move(found);
            }
            break;
        }
    }
}

void SoundPicker::close() noexcept
{
    open_ = false;
}

std::vector<std::size_t> SoundPicker::in_family(SoundFamily family) const
{
    std::vector<std::size_t> out;
    const auto& lib = library();
    for (std::size_t i = 0; i < lib.size(); ++i) {
        if (lib[i].family == family) {
            out.push_back(i);
        }
    }
    return out;
}

std::optional<std::size_t> SoundPicker::pick(std::size_t index)
{
    const auto& lib = library();
    if (index >= lib.size()) {
        return std::nullopt;
    }
    chosen_ = index;
    family_ = lib[index].family;
    mine_ = false;
    pack_.clear(); // issue #253
    loaded_ = true;
    return index;
}

std::optional<std::size_t> SoundPicker::step(int direction)
{
    const auto list = shown();
    if (list.empty() || direction == 0) {
        return std::nullopt;
    }
    const auto at = chosen_ ? std::find(list.begin(), list.end(), *chosen_) : list.end();
    std::size_t i = 0;
    if (at == list.end()) {
        i = direction > 0 ? 0 : list.size() - 1;
    } else {
        const auto n = static_cast<std::ptrdiff_t>(list.size());
        const auto pos = (static_cast<std::ptrdiff_t>(at - list.begin()) + (direction > 0 ? 1 : -1) + n) % n;
        i = static_cast<std::size_t>(pos);
    }
    return pick(list[i]);
}

void SoundPicker::pick_saved() noexcept
{
    chosen_.reset();
    loaded_ = true;
}

engine::SetModulators SoundPicker::release(engine::SetModulators bank) const
{
    for (const std::size_t s : slots_) {
        if (s < engine::modulator_count) {
            bank.slots[s] = engine::ModulatorSettings{};
        }
    }
    std::erase_if(bank.assignments, [this](const engine::ModAssignment& a) {
        return std::find(slots_.begin(), slots_.end(), static_cast<std::size_t>(a.modulator)) != slots_.end();
    });
    return bank;
}

// ---------------------------------------------------------------------------
// Layout

namespace {

// The header, the tabs (the six families and MINE) and the bar; `y` comes
// back as the top of what is under the tabs, `bar_y` as the bar's top.
SoundPickerLayout picker_frame(int width, int height, int extra_row, int& y, int& bar_y, PickerTabs tabs)
{
    using namespace sound_picker;
    SoundPickerLayout l;
    const int w = std::max(0, width - 2 * pad);
    y = pad;
    l.save = {pad + std::max(0, w - save_w), y, std::min(w, save_w), header_h};
    l.import_file = {std::max(pad, l.save.x - gap - import_w), y, std::min(import_w, std::max(0, l.save.x - gap - pad)),
                     header_h};
    // Issue #245: INSTALL PACK... left of IMPORT...
    l.install_pack = {std::max(pad, l.import_file.x - gap - install_w), y,
                      std::min(install_w, std::max(0, l.import_file.x - gap - pad)), header_h};
    l.header = {pad, y, std::max(0, l.install_pack.x - gap - pad), header_h};
    y += header_h + 4;
    // The six families, the packs' tabs (issue #253), MINE across. Even
    // while each is at least tab_min_w wide; else the pack tabs that fit at
    // it (at least one) and MORE after them.
    constexpr int fixed = static_cast<int>(sound_family_count) + 1;
    const int packs = static_cast<int>(std::min<std::size_t>(tabs.packs, 4096));
    int shown = packs;
    bool more = false;
    int tab_w = std::max(0, (w - (fixed + packs - 1) * gap) / (fixed + packs));
    if (packs > 0 && tab_w < tab_min_w) {
        const int room = w - more_packs_w - gap;
        const int fit = (room + gap) / (tab_min_w + gap);
        const int n = std::clamp(fit - fixed, 1, packs);
        if (n < packs) {
            more = true;
            shown = n;
            tab_w = std::max(0, (room - (fixed + shown - 1) * gap) / (fixed + shown));
        }
    }
    int x = pad;
    for (std::size_t i = 0; i < sound_family_count; ++i) {
        l.tabs[i] = {x, y, tab_w, tab_h};
        x += tab_w + gap;
    }
    l.pack_tabs.assign(tabs.packs, Rect{});
    l.packs_shown = static_cast<std::size_t>(shown);
    const std::size_t first = more && tabs.first_pack < tabs.packs ? tabs.first_pack : 0;
    for (int k = 0; k < shown; ++k) { // the slots stay where they are when the last window is short
        const std::size_t p = first + static_cast<std::size_t>(k);
        if (p < tabs.packs) {
            l.pack_tabs[p] = {x, y, tab_w, tab_h};
        }
        x += tab_w + gap;
    }
    if (more) {
        l.more_packs = {x, y, more_packs_w, tab_h};
        x += more_packs_w + gap;
    }
    l.mine = {x, y, tab_w, tab_h};
    y += tab_h + gap + extra_row;
    // The bar at the bottom: ◀ ▶, the line, UNDO, DONE.
    bar_y = std::max(y, height - pad - bar_h);
    l.prev = {pad, bar_y, arrow_w, bar_h};
    l.next = {l.prev.right() + gap, bar_y, arrow_w, bar_h};
    l.done = {pad + w - done_w, bar_y, done_w, bar_h};
    l.undo = {l.done.x - gap - undo_w, bar_y, undo_w, bar_h};
    l.line = {l.next.right() + gap, bar_y, std::max(0, l.undo.x - gap - l.next.right() - gap), bar_h};
    const int body_y = l.mine.bottom() + gap;
    l.body = {pad, body_y, w, std::max(0, bar_y - gap - body_y)};
    return l;
}

// The tiles: as many columns as fit (at most columns_max), rows as tall as
// the room lets them (min..max), as even as they go.
void grid_tiles(SoundPickerLayout& l, int w, int y, int bar_y, int n)
{
    using namespace sound_picker;
    const int grid_h = std::max(0, bar_y - gap - y);
    int cols = std::clamp((w + gap) / (tile_min_w + gap), 1, columns_max);
    if (n > 0) {
        // Rows as even as they go: 7 at 5 columns is 4 + 3.
        const int rows_needed = (std::min(cols, n) + n - 1) / std::min(cols, n);
        cols = (n + rows_needed - 1) / rows_needed;
    }
    l.columns = cols;
    const int rows = n > 0 ? (n + cols - 1) / cols : 0;
    const int tile_w = std::max(0, (w - (cols - 1) * gap) / cols);
    const int tile_h = rows > 0 ? std::clamp((grid_h - (rows - 1) * gap) / rows, tile_min_h, tile_max_h) : 0;
    for (int i = 0; i < n; ++i) {
        const int r = i / cols;
        const int c = i % cols;
        const Rect t{pad + c * (tile_w + gap), y + r * (tile_h + gap), tile_w, tile_h};
        l.tiles.push_back(t.bottom() <= bar_y - gap + 1 ? t : Rect{});
    }
}

} // namespace

SoundPickerLayout layout_sound_picker(int width, int height, std::size_t tiles, PickerTabs tabs)
{
    using namespace sound_picker;
    int y = 0;
    int bar_y = 0;
    SoundPickerLayout l = picker_frame(width, height, 0, y, bar_y, tabs);
    grid_tiles(l, std::max(0, width - 2 * pad), y, bar_y, static_cast<int>(tiles));
    return l;
}

SoundPickerLayout layout_mine(int width, int height, std::size_t sounds, std::size_t page, std::size_t categories,
                              std::size_t first_category, PickerTabs tabs)
{
    using namespace sound_picker;
    const int w = std::max(0, width - 2 * pad);
    // The category row only where it leaves room for the bar.
    int y = 0;
    int bar_y = 0;
    (void)picker_frame(width, height, 0, y, bar_y, tabs);
    const bool row = y + category_gap + category_h + bar_h + pad <= height;
    SoundPickerLayout l = picker_frame(width, height, row ? category_gap + category_h : 0, y, bar_y, tabs);
    l.categories.assign(categories + 1, Rect{});

    // How many tiles a page holds: full rows at the smallest tile.
    const int grid_h = std::max(0, bar_y - gap - y);
    const int cols = std::clamp((w + gap) / (tile_min_w + gap), 1, columns_max);
    const int rows = std::max(0, (grid_h + gap) / (tile_min_h + gap));
    l.per_page = static_cast<std::size_t>(cols * rows);
    l.pages = l.per_page == 0 || sounds == 0 ? 1 : (sounds + l.per_page - 1) / l.per_page;
    page = std::min(page, l.pages - 1);
    l.hint = {pad, y, w, grid_h};

    if (row) {
        const int ry = y - gap - category_h;
        int right = pad + w;
        l.del = {right - manage_w, ry, manage_w, category_h};
        right = l.del.x - gap;
        l.rename = {right - manage_w, ry, manage_w, category_h};
        right = l.rename.x - gap;
        if (l.pages > 1) {
            l.page = {right - page_w, ry, page_w, category_h};
            right = l.page.x - gap;
        }
        // ALL and the categories, as wide as they go; MORE when they don't fit.
        const int room = std::max(0, right - gap - pad);
        const int n = static_cast<int>(categories) + 1;
        int cat_w = n > 0 ? std::min(category_max_w, (room - (n - 1) * gap) / n) : 0;
        int shown = n;
        if (cat_w < category_min_w) {
            cat_w = category_min_w;
            shown = std::max(1, (room - more_w) / (category_min_w + gap)); // ALL and some, then MORE
            cat_w = std::clamp((room - more_w - shown * gap) / shown, category_min_w, category_max_w); // the row filled
        }
        int x = pad;
        l.categories[0] = {x, ry, cat_w, category_h};
        x += cat_w + gap;
        const std::size_t first = shown < n && categories > 0 ? first_category % categories : 0;
        for (int k = 1; k < shown; ++k) {
            const std::size_t c = first + static_cast<std::size_t>(k - 1);
            if (c >= categories) {
                break;
            }
            l.categories[c + 1] = {x, ry, cat_w, category_h};
            x += cat_w + gap;
        }
        if (shown < n) {
            l.more = {x, ry, more_w, category_h};
        }
    }

    // The page's tiles: as factory tiles when they all fit, else full rows.
    const std::size_t from = page * l.per_page;
    const std::size_t on_page = l.per_page == 0 ? 0 : std::min(l.per_page, sounds - std::min(sounds, from));
    if (l.pages <= 1) {
        grid_tiles(l, w, y, bar_y, static_cast<int>(on_page));
    } else {
        l.columns = cols;
        const int tile_w = std::max(0, (w - (cols - 1) * gap) / cols);
        const int tile_h = std::clamp((grid_h - (rows - 1) * gap) / std::max(1, rows), tile_min_h, tile_max_h);
        for (int i = 0; i < static_cast<int>(on_page); ++i) {
            l.tiles.push_back({pad + (i % cols) * (tile_w + gap), y + (i / cols) * (tile_h + gap), tile_w, tile_h});
        }
    }
    return l;
}

std::size_t pack_tabs_first(std::size_t pack, std::size_t shown) noexcept
{
    return shown == 0 ? 0 : pack / shown * shown;
}

std::size_t pack_tabs_more(std::size_t first, std::size_t shown, std::size_t packs) noexcept
{
    return shown == 0 || first + shown >= packs ? 0 : first + shown;
}

namespace {

// INSTRUMENTS' rows (issue #245) and a pack tab's (issue #253, under its
// header line: `tab_line` true).
SoundPickerLayout layout_rows(int width, int height, const std::vector<std::size_t>& rows, bool pack_tile,
                              std::size_t page, PickerTabs tabs, bool tab_line)
{
    using namespace sound_picker;
    int y = 0;
    int bar_y = 0;
    SoundPickerLayout l = picker_frame(width, height, 0, y, bar_y, tabs);
    const int w = std::max(0, width - 2 * pad);
    if (tab_line && y + tab_line_h + gap + row_min_h <= bar_y - gap) {
        l.tab_line = {pad, y, w, tab_line_h};
        y += tab_line_h + gap;
    }
    const int title_w = std::min(row_title_w, w / 4);
    const int room = std::max(0, w - title_w - gap);
    const auto per_line_max = static_cast<std::size_t>(std::max(1, (room + gap) / (row_tile_min_w + gap)));

    // The lines: each row over as few as hold it (its items spread evenly:
    // 8 over 2 lines is 4 + 4), then the wide tile.
    struct Line {
        std::size_t row = 0;
        bool pack_tile = false;
        std::size_t first = 0; // the line's first item (in the tab's order)
        std::size_t count = 0;
    };
    std::vector<Line> lines;
    std::size_t items = 0;
    for (std::size_t r = 0; r < rows.size(); ++r) {
        const std::size_t n = rows[r];
        if (n == 0) {
            continue;
        }
        const std::size_t k = (n + per_line_max - 1) / per_line_max;
        for (std::size_t j = 0; j < k; ++j) {
            const std::size_t count = n / k + (j < n % k ? 1 : 0);
            lines.push_back({r, false, items, count});
            items += count;
        }
    }
    if (pack_tile) {
        lines.push_back({0, true, items, 0});
    }

    // As many lines a page as fit at the smallest height; all of them when
    // they fit.
    const int grid_h = std::max(0, bar_y - gap - y);
    const auto line_count = static_cast<int>(lines.size());
    int per_page = std::max(1, line_count);
    if (line_count > 0 && (grid_h - (line_count - 1) * gap) / line_count < row_min_h) {
        per_page = std::max(1, (grid_h + gap) / (row_min_h + gap));
    }
    l.per_page = static_cast<std::size_t>(per_page);
    l.pages = line_count == 0 ? 1 : static_cast<std::size_t>((line_count + per_page - 1) / per_page);
    page = std::min(page, l.pages - 1);
    const int line_h = std::clamp((grid_h - (per_page - 1) * gap) / per_page, row_min_h, row_max_h);
    l.hint = {pad, y, w, grid_h};
    l.tiles.assign(items, Rect{});
    l.item_page.assign(items, 0);
    l.row_titles.assign(rows.size(), Rect{});

    for (std::size_t li = 0; li < lines.size(); ++li) {
        const Line& line = lines[li];
        const std::size_t on = li / static_cast<std::size_t>(per_page);
        for (std::size_t k = 0; k < line.count; ++k) {
            l.item_page[line.first + k] = on;
        }
        if (line.pack_tile) {
            l.pack_tile_page = on;
        }
        if (on != page) {
            continue;
        }
        const int ly = y + static_cast<int>(li - page * static_cast<std::size_t>(per_page)) * (line_h + gap);
        if (ly + line_h > bar_y - gap + 1) {
            continue; // no room (a block lower than one line)
        }
        if (line.pack_tile) {
            l.pack_tile = {pad, ly, w, line_h};
            continue;
        }
        if (l.row_titles[line.row].empty()) {
            l.row_titles[line.row] = {pad, ly, title_w, line_h};
        }
        const auto c = static_cast<int>(line.count);
        const int tile_w = std::min(row_tile_max_w, std::max(0, (room - (c - 1) * gap) / std::max(1, c)));
        for (int k = 0; k < c; ++k) {
            l.tiles[line.first + static_cast<std::size_t>(k)] = {pad + title_w + gap + k * (tile_w + gap), ly, tile_w,
                                                                 line_h};
        }
    }
    l.columns = static_cast<int>(per_line_max);

    // PAGE in the bar, left of UNDO, when the lines take more than one.
    if (l.pages > 1) {
        l.page = {std::max(l.line.x, l.undo.x - gap - page_w), bar_y, std::min(page_w, l.line.w), bar_h};
        l.line.w = std::max(0, l.page.x - gap - l.line.x);
    }
    return l;
}

} // namespace

SoundPickerLayout layout_instruments(int width, int height, const std::vector<std::size_t>& rows, bool pack_tile,
                                     std::size_t page, PickerTabs tabs)
{
    auto l = layout_rows(width, height, rows, pack_tile, page, tabs, false);
    // Issue #394: GET VOICES... left of INSTALL PACK..., from the header's room.
    using namespace sound_picker;
    const int w = std::min(get_voices_w, std::max(0, l.install_pack.x - gap - l.header.x - 200));
    if (w > 0) {
        l.get_voices = {l.install_pack.x - gap - w, l.install_pack.y, w, l.install_pack.h};
        l.header.w = std::max(0, l.get_voices.x - gap - l.header.x);
    }
    return l;
}

SoundPickerLayout layout_pack_tab(int width, int height, const std::vector<std::size_t>& rows, std::size_t page,
                                  PickerTabs tabs)
{
    // The line only where it costs the rows no line on a page (the panel
    // then puts the licence in the header).
    auto with_line = layout_rows(width, height, rows, false, page, tabs, true);
    auto without = layout_rows(width, height, rows, false, page, tabs, false);
    return with_line.per_page >= without.per_page ? with_line : without;
}

} // namespace pun::ui
