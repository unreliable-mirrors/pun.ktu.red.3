// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/control_dump.hpp>

#include <pun/engine/engine.hpp>
#include <pun/engine/hum_to_clip.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/mod_matrix.hpp>
#include <pun/ui/clip_bar.hpp>
#include <pun/ui/controls.hpp>
#include <pun/ui/export_panel.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/hum_preview.hpp>
#include <pun/ui/master_tab.hpp>
#include <pun/ui/midi_fx_row.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/view_model.hpp>
#include <pun/ui/visuals.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pun::ui {

namespace {

using Controls = std::vector<DumpedControl>;

// The sample rate the texts that depend on it are written at (BITCRUSHER's Rate).
constexpr double dump_sample_rate = 48000.0;
// The bottom row's content at 1920 (the tabs' layouts).
constexpr int dump_width = 1920 - frame::switcher_width;

std::string upper(std::string_view s)
{
    std::string out(s);
    for (auto& c : out) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return out;
}

// A readout without the padding that keeps its width (" 30%" -> "30%").
std::string trimmed(std::string_view s)
{
    while (!s.empty() && s.front() == ' ') {
        s.remove_prefix(1);
    }
    while (!s.empty() && s.back() == ' ') {
        s.remove_suffix(1);
    }
    return std::string(s);
}

// A value as the readout has it: float noise gone (Mix 0.3 x 100 is 30, not
// 30.000002), no -0.
float tidy(float v, int decimals)
{
    const double scale = std::pow(10.0, std::clamp(decimals, 0, 6));
    const double r = std::round(static_cast<double>(v) * scale) / scale;
    const float out = std::abs(r - static_cast<double>(v)) <= 1e-4 * std::max(1.0, std::abs(r)) ? static_cast<float>(r) : v;
    return out == 0.0f ? 0.0f : out;
}

// The unit a readout ends with ("+6.0 DB" -> "DB", "95%" -> "%"): what
// follows its last digit, when there is something and no digit in it.
std::string unit_of(std::string_view text)
{
    const auto last = text.find_last_of("0123456789");
    if (last == std::string_view::npos) {
        return {};
    }
    return trimmed(text.substr(last + 1));
}

// A knob's range: `text` is the readout of a value as the screen shows it.
template <class Text>
DumpedRange range_of(const ValueSpec& spec, Text&& text)
{
    DumpedRange r;
    r.min = spec.min;
    r.max = spec.max;
    r.min_text = trimmed(text(spec.min));
    r.max_text = trimmed(text(spec.max));
    if (spec.reversed) { // issue #405: bottom to top, as the control runs (CORRECT: OFF .. 0 MS)
        std::swap(r.min, r.max);
        std::swap(r.min_text, r.max_text);
    }
    r.decimals = spec.decimals;
    r.curve = spec.curve == Curve::exponential ? "exponential" : "linear";
    r.unit = trimmed(spec.unit);
    if (r.unit.empty()) {
        // Units the readout prints itself ("-18.0 DB" from a spec without one):
        // the same at both ends, else none ("1/2D" .. "1/32T").
        const auto lo = unit_of(r.min_text);
        if (!lo.empty() && lo == unit_of(r.max_text)) {
            r.unit = lo;
        }
    }
    return r;
}

template <class Text>
void set_knob(DumpedControl& c, const ValueSpec& spec, float value, Text&& text)
{
    c.kind = "knob";
    c.range = range_of(spec, text);
    c.default_value = tidy(value, spec.decimals);
    c.default_text = trimmed(text(value));
}

void set_choice(DumpedControl& c, std::vector<std::string> choices, int index)
{
    c.kind = choices.size() == 2 && choices[0] == "OFF" && choices[1] == "ON" ? "switch" : "choice";
    c.choices = std::move(choices);
    if (index >= 0 && static_cast<std::size_t>(index) < c.choices.size()) {
        c.default_value = static_cast<float>(index);
        c.default_text = c.choices[static_cast<std::size_t>(index)];
    }
}

void set_switch(DumpedControl& c, bool on)
{
    set_choice(c, {"OFF", "ON"}, on ? 1 : 0);
}

DumpedControl control(std::vector<std::string> path, std::string name, std::string key = {})
{
    DumpedControl c;
    c.path = std::move(path);
    c.name = std::move(name);
    c.key = std::move(key);
    return c;
}

// What a `when` variant differs in: the name, the range and the choices.
bool same_look(const DumpedControl& a, const DumpedControl& b)
{
    return a.name == b.name && a.kind == b.kind && a.range == b.range && a.choices == b.choices;
}

// The controls `read` finds in `base`, each followed by its variants: for
// every other value of every choice, `choose` gives the state with it set
// (none: not settable) and each control whose look changes with it gets a
// copy `when` that choice is set. So TREMOLO's Rate has its FREE Hz and its
// MOD sources, SHAPE's TIME value its BARS and seconds.
template <class State, class Read, class Choose>
void add_with_variants(Controls& out, const State& base, Read&& read, Choose&& choose)
{
    const Controls controls = read(base);
    std::vector<Controls> variants(controls.size());
    for (std::size_t i = 0; i < controls.size(); ++i) {
        const auto& c = controls[i];
        if (c.kind != "choice" || !c.default_value) {
            continue;
        }
        const int now = static_cast<int>(*c.default_value);
        for (int index = 0; index < static_cast<int>(c.choices.size()); ++index) {
            if (index == now) {
                continue;
            }
            const std::optional<State> state = choose(base, i, index);
            if (!state) {
                continue;
            }
            const Controls other = read(*state);
            if (other.size() != controls.size()) {
                continue;
            }
            for (std::size_t j = 0; j < controls.size(); ++j) {
                if (j == i || same_look(controls[j], other[j])) {
                    continue;
                }
                const bool known = std::any_of(variants[j].begin(), variants[j].end(),
                                               [&](const DumpedControl& v) { return same_look(v, other[j]); });
                if (known) {
                    continue;
                }
                auto v = other[j];
                v.when = {{c.name, c.choices[static_cast<std::size_t>(index)]}};
                variants[j].push_back(std::move(v));
            }
        }
    }
    for (std::size_t i = 0; i < controls.size(); ++i) {
        out.push_back(controls[i]);
        for (auto& v : variants[i]) {
            out.push_back(std::move(v));
        }
    }
}

// ---------------------------------------------------------------------------
// TRACK FX: the effects (track_fx_controls) and the channel end

void apply_writes(engine::FxSlotStatus& slot, const TfxWrites& writes)
{
    for (const auto& [index, value] : writes) {
        if (index < engine::effect_param_count) {
            slot.params.values[index] = value;
        } else if (index == mix_index) {
            slot.mix = value;
        } else if (index == rate_source_index) {
            slot.rate_source = static_cast<std::uint8_t>(value);
        }
    }
}

Controls read_track_fx(const engine::FxSlotStatus& slot)
{
    Controls out;
    const auto specs = track_fx_controls(slot.type);
    for (std::size_t i = 0; i < specs.size(); ++i) {
        const auto& s = specs[i];
        auto c = control({"TRACK FX", track_fx_name(slot.type)}, std::string(s.label), std::string(s.key));
        c.level = s.second && !s.also_220 ? "400" : "";
        const auto state = track_fx_ctl_state(slot, i);
        if (s.kind == TfxCtlKind::choice) {
            set_choice(c, track_fx_ctl_choices(slot.type, i), state.index);
        } else {
            const auto spec = track_fx_ctl_value_spec(slot, i);
            set_knob(c, spec, state.value, [&](float v) {
                const auto t = track_fx_value_text(slot, i, v, dump_sample_rate);
                return t ? *t : format_value(spec, v);
            });
        }
        out.push_back(std::move(c));
    }
    return out;
}

void add_track_fx(Controls& out)
{
    for (const auto type : track_fx_addable) {
        add_with_variants(out, track_fx_defaults(type), read_track_fx,
                          [](const engine::FxSlotStatus& slot, std::size_t ctl, int index) {
                              auto s = slot;
                              apply_writes(s, track_fx_set_choice(slot, ctl, index));
                              return std::optional<engine::FxSlotStatus>(s);
                          });
    }
}

// The channel end at 220 and 400: a knob only at 400 is second-level (Knee).
void add_track_channel(Controls& out, const ViewModel::TrackFxView& view)
{
    const auto normal = layout_track_fx(dump_width, BottomHeight::normal);
    const auto grown = layout_track_fx(dump_width, BottomHeight::grown);
    const std::vector<std::string> comp{"TRACK FX", "CHANNEL", "COMP"};
    const std::vector<std::string> channel{"TRACK FX", "CHANNEL"};
    const auto knob = [&](EndCtl ctl) {
        const auto i = static_cast<std::size_t>(ctl);
        const bool is_comp = ctl < EndCtl::level;
        auto c = control(is_comp ? comp : channel, std::string(end_ctl_label(ctl)));
        c.level = normal.ctl[i].empty() && !grown.ctl[i].empty() ? "400" : "";
        const auto spec = end_ctl_value_spec(ctl);
        set_knob(c, spec, end_ctl_value(ctl, view.comp, view.channel.level_db, view.channel.pan), [&](float v) {
            const auto t = end_ctl_value_text(ctl, v);
            return t ? *t : format_value(spec, v);
        });
        out.push_back(std::move(c));
    };
    // The ON square and AUTO, MUTE/SOLO and CUE are the component's words
    // (TrackFx.cpp), the knobs the model's.
    auto on = control(comp, "ON");
    set_switch(on, view.comp.on);
    out.push_back(std::move(on));
    for (const auto ctl : {EndCtl::comp_thresh, EndCtl::comp_ratio, EndCtl::comp_makeup, EndCtl::comp_attack,
                           EndCtl::comp_release}) {
        knob(ctl);
    }
    auto automatic = control(comp, "Auto");
    set_switch(automatic, view.comp.auto_makeup);
    out.push_back(std::move(automatic));
    knob(EndCtl::comp_knee);
    knob(EndCtl::level);
    knob(EndCtl::pan);
    auto mute_solo = control(channel, "MUTE/SOLO");
    set_choice(mute_solo, {"OFF", "MUTE", "SOLO"},
               static_cast<int>(mute_solo_of(view.channel.mute, view.solo)));
    out.push_back(std::move(mute_solo));
    auto cue = control(channel, "CUE");
    set_switch(cue, view.cue);
    out.push_back(std::move(cue));
}

// ---------------------------------------------------------------------------
// MASTER: its knobs and switches, in the sections the tab lays them out in

constexpr std::array<std::string_view, master_section_count> master_section_names{
    "COMP", "LIMIT", "OUT", "OUTPUTS", "CUE", "CLICK"};

std::vector<std::string> master_path(const MasterLayout& layout, const Rect& r)
{
    const int cx = r.x + r.w / 2;
    const int cy = r.y + r.h / 2;
    for (std::size_t s = 0; s < master_section_count; ++s) {
        const auto& sec = layout.section[s];
        if (!sec.empty() && cx >= sec.x && cx < sec.right() && cy >= sec.y && cy < sec.bottom()) {
            return {"MASTER", std::string(master_section_names[s])};
        }
    }
    return {"MASTER"};
}

void add_master(Controls& out, const ViewModel::MasterTabView& view, const ClickView& click)
{
    const auto normal = layout_master(dump_width, BottomHeight::normal);
    const auto grown = layout_master(dump_width, BottomHeight::grown);
    Controls controls;
    // The ON squares in the heads, first in their sections.
    for (std::size_t i = 0; i < master_switch_count; ++i) {
        const auto sw = static_cast<MasterSwitch>(i);
        if (!is_master_on_square(sw)) {
            continue;
        }
        auto c = control({"MASTER", sw == MasterSwitch::comp_on ? "COMP" : "LIMIT"}, "ON");
        set_choice(c, master_switch_choices(sw), master_switch_index(sw, view, click));
        controls.push_back(std::move(c));
    }
    for (std::size_t i = 0; i < master_ctl_count; ++i) {
        const auto ctl = static_cast<MasterCtl>(i);
        auto c = control(master_path(grown, grown.ctl[i]), std::string(master_ctl_label(ctl)));
        c.level = normal.ctl[i].empty() && !grown.ctl[i].empty() ? "400" : "";
        const auto spec = master_ctl_spec(ctl, view);
        set_knob(c, spec, master_ctl_value(ctl, view, click), [&](float v) {
            const auto t = master_ctl_text(ctl, view, v);
            return t ? *t : format_value(spec, v);
        });
        controls.push_back(std::move(c));
    }
    for (std::size_t i = 0; i < master_switch_count; ++i) {
        const auto sw = static_cast<MasterSwitch>(i);
        if (is_master_on_square(sw)) {
            continue;
        }
        auto c = control(master_path(grown, grown.sw[i]), std::string(master_switch_label(sw)));
        c.level = normal.sw[i].empty() && !grown.sw[i].empty() ? "400" : "";
        set_choice(c, master_switch_choices(sw), master_switch_index(sw, view, click));
        controls.push_back(std::move(c));
    }
    for (auto& c : controls) {
        out.push_back(std::move(c));
    }
}

// ---------------------------------------------------------------------------
// MIDI FX (midi_fx_controls)

engine::MidiFxParams with_writes(engine::MidiFxParams params, const MidiFxWrites& writes)
{
    for (const auto& [index, value] : writes) {
        if (index < engine::midi_fx_param_count) {
            params.values[index] = value;
        }
    }
    return params;
}

void add_midi_fx(Controls& out)
{
    for (const auto type : midi_fx_addable) {
        const auto read = [type](const engine::MidiFxParams& params) {
            Controls controls;
            const auto specs = midi_fx_controls(type);
            for (std::size_t i = 0; i < specs.size(); ++i) {
                const auto& s = specs[i];
                auto c = control({"MIDI FX", midi_fx_name(type)}, std::string(s.label), std::string(s.key));
                const auto state = midi_fx_ctl_state(type, i, params);
                if (s.kind == FxCtlKind::choice) {
                    set_choice(c, midi_fx_ctl_choices(type, i), state.index);
                } else if (s.kind == FxCtlKind::tile) {
                    const auto spec = midi_fx_ctl_value_spec(type, i);
                    // The readout as the tile shows it at that value (the
                    // state's text where it has one: GLIDE's synced Time).
                    set_knob(c, spec, state.value, [&](float v) {
                        const auto st = midi_fx_ctl_state(type, i, with_writes(params, midi_fx_set_value(type, i, v)));
                        return st.text.empty() ? format_value(spec, v) : st.text;
                    });
                } else {
                    c.kind = "button";
                    c.default_text = state.text;
                }
                controls.push_back(std::move(c));
            }
            return controls;
        };
        add_with_variants(out, engine::default_midi_fx_params(type), read,
                          [type](const engine::MidiFxParams& params, std::size_t ctl, int index) {
                              return std::optional<engine::MidiFxParams>(
                                  with_writes(params, midi_fx_set_choice(type, ctl, index)));
                          });
    }
}

// ---------------------------------------------------------------------------
// MODULATORS (mod_type_rows; the GATE's page, mod_gate_rows)

// MACRO's Knob (PICKUP / JUMP, issue #128): an app-side setting of the
// mapping, not a ModCtl; marked by ModCtl::count in the list below.
constexpr ModCtl macro_pickup = ModCtl::count;

// The editor's controls in the order mod_knob_panel reads them: the rows,
// with what is drawn outside them (issue #379): MACRO's Knob between its top
// row (empty) and its knobs, SCENE's Default (the grid's DEFAULT bar) before
// Smooth.
std::vector<ModCtl> mod_editor_ctls(engine::ModType type, ModCtlRows rows)
{
    std::vector<ModCtl> all(rows.top.begin(), rows.top.end());
    if (type == engine::ModType::macro) {
        all.push_back(macro_pickup);
    }
    if (type == engine::ModType::scene) {
        all.push_back(ModCtl::scene_default);
    }
    all.insert(all.end(), rows.bottom.begin(), rows.bottom.end());
    return all;
}

void add_modulators(Controls& out)
{
    const auto read_ctls = [](std::vector<std::string> path, std::vector<ModCtl> ctls) {
        return [area = std::move(path), ctls](const engine::ModulatorSettings& s) {
            Controls controls;
            for (const auto ctl : ctls) {
                if (ctl == macro_pickup) {
                    // A new mapping's: PICKUP (Mapping::macro_jump off).
                    auto c = control(area, "Knob", "macro_pickup");
                    set_choice(c, {"PICKUP", "JUMP"}, 0);
                    controls.push_back(std::move(c));
                    continue;
                }
                auto c = control(area, std::string(mod_ctl_label(ctl)), std::string(mod_ctl_key(ctl)));
                if (mod_ctl_is_choice(ctl)) {
                    std::vector<std::string> choices;
                    for (const auto name : mod_ctl_choices(ctl)) {
                        choices.emplace_back(name);
                    }
                    set_choice(c, std::move(choices), mod_ctl_index(ctl, s));
                } else {
                    const auto spec = mod_ctl_spec(ctl, s);
                    set_knob(c, spec, mod_ctl_value(ctl, s), [&](float v) { return mod_ctl_text(ctl, s, v); });
                }
                controls.push_back(std::move(c));
            }
            return controls;
        };
    };
    const auto choose_in = [](std::vector<ModCtl> ctls) {
        return [ctls](const engine::ModulatorSettings& s, std::size_t i,
                      int index) -> std::optional<engine::ModulatorSettings> {
            const auto ctl = ctls[i];
            if (ctl == macro_pickup) {
                return std::nullopt; // the mapping's; changes no other control
            }
            auto next = s;
            next.values[mod_ctl_setting(ctl, s)] = mod_choice_setting_value(ctl, index);
            return next;
        };
    };
    for (const auto type : mod_editor_types) {
        const auto ctls = mod_editor_ctls(type, mod_type_rows(type));
        add_with_variants(out, engine::default_modulator_settings(type),
                          read_ctls({"MODULATORS", std::string(mod_type_name(type))}, ctls), choose_in(ctls));
    }
    // The GATE (every type's): an LFO's, as a new one has it.
    const auto gate = mod_editor_ctls(engine::ModType::none, mod_gate_rows());
    add_with_variants(out, engine::default_modulator_settings(engine::ModType::lfo),
                      read_ctls({"MODULATORS", "GATE"}, gate), choose_in(gate));
}

// ---------------------------------------------------------------------------
// SHAPE (shape_ctl_spec) and the SPEECH sound's controls in it

struct SoundKind {
    std::string_view name;
    ShapeSoundView view;
};
const std::array<SoundKind, 10>& sound_kinds()
{
    using SM = engine::SliceMode;
    static const std::array<SoundKind, 10> kinds{{
        {"SAMPLE", ShapeSoundView{}},
        {"STEREO", ShapeSoundView{.stereo = true}},
        {"SLICES", ShapeSoundView{.slices = true, .slice_mode = SM::transients}},
        {"SLICES EQUAL", ShapeSoundView{.slices = true, .slice_mode = SM::equal}},
        {"SLICES GRID", ShapeSoundView{.slices = true, .slice_mode = SM::grid}},
        {"BARS", ShapeSoundView{.bars = true}},
        {"WARP", ShapeSoundView{.bars = true, .warp = true, .warp_edit = true}},
        {"OSC", ShapeSoundView{.osc = true}},
        {"SPEECH", ShapeSoundView{.speech = true}},
        {"KEYMAP", ShapeSoundView{.keymap = true}},
    }};
    return kinds;
}

constexpr std::array<std::string_view, env_view_count> env_names{"AMP", "FILTER", "FM", "PITCH"};
constexpr std::array<std::string_view, static_cast<std::size_t>(CtlSection::count)> section_names{
    "TIME", "ROOT", "PLAY", "TEMPO", "ENVELOPES", "NEW SOUND", "CHANNELS", "WARP", "TAPE", "FILTER", "FM", "A/B",
    "SPEECH", "PITCH MOVEMENT", "VOICE COLOUR", "ROBOT"};

// Where a SHAPE control is: the sounds and envelope views it shows in.
struct ShapePlace {
    std::vector<std::string> path;
    std::vector<std::string> shown_for;
    enum class Zone : std::uint8_t { sample, osc, speech } zone = Zone::sample;
};

ShapePlace shape_place(ShapeCtl ctl)
{
    ShapePlace p;
    std::vector<std::string_view> sounds;
    std::vector<std::string_view> envs;
    // Either sound's (OCT and cents are per sound: B's show while B is edited).
    for (const auto& kind : sound_kinds()) {
        for (std::size_t n = 0; n < env_view_count * 2; ++n) {
            const std::size_t e = n % env_view_count;
            auto view = kind.view;
            view.target = n < env_view_count ? engine::SoundSlot::a : engine::SoundSlot::b;
            if (shape_ctl_in_view(ctl, static_cast<EnvView>(e), view)) {
                if (std::find(sounds.begin(), sounds.end(), kind.name) == sounds.end()) {
                    sounds.push_back(kind.name);
                }
                if (std::find(envs.begin(), envs.end(), env_names[e]) == envs.end()) {
                    envs.push_back(env_names[e]);
                }
            }
        }
    }
    if (sounds.size() < sound_kinds().size()) {
        for (const auto s : sounds) {
            p.shown_for.emplace_back(s);
        }
    }
    const auto only = [&](std::initializer_list<std::string_view> allowed) {
        return !sounds.empty() && std::all_of(sounds.begin(), sounds.end(), [&](std::string_view s) {
            return std::find(allowed.begin(), allowed.end(), s) != allowed.end();
        });
    };
    const auto& spec = shape_ctl_spec(ctl);
    if (only({"SPEECH"})) {
        p.path = {"SPEECH"};
        p.zone = ShapePlace::Zone::speech;
    } else if (only({"OSC", "SPEECH"})) {
        p.path = {"SHAPE", "OSCILLATOR"};
        p.zone = ShapePlace::Zone::osc;
    } else if (only({"SLICES", "SLICES EQUAL", "SLICES GRID"})) {
        p.path = {"SHAPE", "SLICES"};
    } else if (spec.section == CtlSection::env && envs.size() == 1) {
        p.path = {"SHAPE", "ENVELOPES", std::string(envs.front())};
    } else {
        p.path = {"SHAPE", std::string(section_names[static_cast<std::size_t>(spec.section)])};
    }
    return p;
}

void add_shape(Controls& out)
{
    // A new zone with a sound in A (2 s of silence: TIME's modes need a
    // source to switch), an oscillator's (A and B), a SPEECH sound's.
    engine::SamplerZone sample{};
    const std::vector<float> silence(static_cast<std::size_t>(2.0 * dump_sample_rate), 0.0f);
    sample.source = engine::Sample::make_mono(dump_sample_rate, silence);
    sample.sample = sample.source;
    using engine::SoundSlot;
    const std::array<engine::SamplerZone, 3> zones{sample, with_osc(with_osc(sample, SoundSlot::a), SoundSlot::b),
                                                  with_speech(with_speech(sample, SoundSlot::a), SoundSlot::b)};
    std::array<ShapePlace, shape_ctl_count> places;
    for (std::size_t i = 0; i < shape_ctl_count; ++i) {
        places[i] = shape_place(static_cast<ShapeCtl>(i));
    }
    const ShapeCtlContext context{};
    const ShapeKeys keys{};
    for (std::size_t z = 0; z < zones.size(); ++z) {
        // The controls whose home is this zone (the sample's, the
        // oscillator's, SPEECH's), read from it.
        std::vector<ShapeCtl> ctls;
        for (std::size_t i = 0; i < shape_ctl_count; ++i) {
            if (static_cast<std::size_t>(places[i].zone) == z) {
                ctls.push_back(static_cast<ShapeCtl>(i));
            }
        }
        const auto read = [&](const engine::SamplerZone& zone) {
            Controls controls;
            const auto states = shape_ctl_states(zone, keys, context);
            const auto mode =
                static_cast<engine::TimeMode>(states[static_cast<std::size_t>(ShapeCtl::time_mode)].index);
            for (const auto ctl : ctls) {
                const auto i = static_cast<std::size_t>(ctl);
                const auto& spec = shape_ctl_spec(ctl);
                const auto& st = states[i];
                std::string name(ctl == ShapeCtl::time_value ? time_label(mode) : spec.label);
                if (name.empty()) {
                    // A button sharing its neighbour's label line ("+", "2"): its
                    // word; a display without one ("TIME READOUT"): its name.
                    name = spec.kind == CtlKind::display || st.text.empty() ? upper(spec.name) : st.text;
                    std::replace(name.begin(), name.end(), '_', ' ');
                }
                auto c = control(places[i].path, name, shape_action_name(ctl));
                c.shown_for = places[i].shown_for;
                switch (spec.kind) {
                case CtlKind::choice: set_choice(c, shape_ctl_choices(ctl), st.index); break;
                case CtlKind::tile:
                case CtlKind::slider: {
                    const auto vs = ctl == ShapeCtl::cutoff ? shape_cutoff_value_spec(zone.filter.key) // issue #440
                                                            : shape_ctl_value_spec(ctl, mode);
                    set_knob(c, vs, st.value, [&](float v) {
                        const auto t = shape_ctl_value_text(ctl, v, mode);
                        return t ? *t : format_value(vs, v);
                    });
                    break;
                }
                case CtlKind::on: set_switch(c, st.on); break;
                case CtlKind::tap:
                    c.kind = "button";
                    c.default_text = st.text;
                    break;
                case CtlKind::display: c.kind = "display"; break;
                }
                controls.push_back(std::move(c));
            }
            return controls;
        };
        add_with_variants(out, zones[z], read, [&](const engine::SamplerZone& zone, std::size_t i, int index) {
            return std::optional<engine::SamplerZone>(set_shape_choice(zone, ctls[i], index, context));
        });
    }
}

// ---------------------------------------------------------------------------
// The panels whose choices are the model's words and whose labels are their
// components' (HumPanel, ExportPanel, the VIS strip, the top bar, the CLIP BAR)

template <class Word>
std::vector<std::string> words_of(std::size_t count, Word&& word)
{
    std::vector<std::string> out;
    for (std::size_t i = 0; i < count; ++i) {
        out.emplace_back(word(i));
    }
    return out;
}

void add_hum(Controls& out)
{
    const HumChoices choices{};
    auto scale = control({"HUM"}, "Scale", std::string(hum_action_name(HumCtl::scale)));
    set_choice(scale, words_of(engine::hum_scale_count, [](std::size_t i) {
                   return std::string(engine::hum_scale_name(static_cast<engine::HumScale>(i)));
               }),
               static_cast<int>(choices.scale));
    out.push_back(std::move(scale));
    auto root = control({"HUM"}, "Root", std::string(hum_action_name(HumCtl::root)));
    set_choice(root, words_of(12, [](std::size_t i) { return std::string(hum_root_name(static_cast<std::uint32_t>(i))); }),
               static_cast<int>(choices.root));
    out.push_back(std::move(root));
    auto oct = control({"HUM"}, "Oct", std::string(hum_action_name(HumCtl::oct)));
    set_knob(oct, ValueSpec{static_cast<float>(-hum_oct_max), static_cast<float>(hum_oct_max), 0.0f, 0},
             static_cast<float>(choices.octaves),
             [](float v) { return hum_oct_text(static_cast<int>(v)); });
    out.push_back(std::move(oct));
    auto strength = control({"HUM"}, "Strength", std::string(hum_action_name(HumCtl::strength)));
    const auto spec = hum_strength_spec();
    set_knob(strength, spec, static_cast<float>(choices.strength * 100.0), [&](float v) { return format_value(spec, v); });
    out.push_back(std::move(strength));
}

void add_export(Controls& out)
{
    const ExportChoices choices{};
    const auto add = [&](std::string name, std::vector<std::string> options, int index) {
        auto c = control({"EXPORT"}, std::move(name));
        set_choice(c, std::move(options), index);
        out.push_back(std::move(c));
    };
    add("RANGE", words_of(export_range_count, [](std::size_t i) {
            return std::string(export_range_word(static_cast<ExportRangeChoice>(i)));
        }),
        static_cast<int>(choices.range));
    add("FORMAT", words_of(export_format_count, [](std::size_t i) {
            return std::string(export_format_word(static_cast<ExportFormatChoice>(i)));
        }),
        static_cast<int>(choices.format));
    add("RATE", words_of(export_rate_count, [](std::size_t i) {
            return std::string(export_rate_word(static_cast<ExportRateChoice>(i)));
        }),
        static_cast<int>(choices.rate));
    add("TAIL", words_of(export_tail_count, [](std::size_t i) {
            return std::string(export_tail_word(static_cast<ExportTailChoice>(i)));
        }),
        static_cast<int>(choices.tail));
    add("STEMS", {"OFF", "ON"}, choices.stems ? 1 : 0);
    add("NORMALIZE", {"OFF", "ON"}, choices.normalize ? 1 : 0);
}

void add_visuals(Controls& out)
{
    const visuals::Settings settings{};
    const auto add = [&](std::string name, std::vector<std::string> options, int index) {
        auto c = control({"VISUALS"}, std::move(name));
        set_choice(c, std::move(options), index);
        out.push_back(std::move(c));
    };
    // The GIF part (< and > step it, a tap opens the picker, issue #379):
    // the picker's default slots, then LOAD GIF... for a file.
    add("GIF", words_of(static_cast<std::size_t>(visuals::default_slots),[](std::size_t i) { return visuals::slot_name(static_cast<int>(i)); }),
        settings.slot);
    auto load = control({"VISUALS"}, std::string(visuals::load_gif_word));
    load.kind = "button";
    out.push_back(std::move(load));
    add("LOOK", words_of(3, [](std::size_t i) { return std::string(visuals::look_name(static_cast<visuals::Look>(i))); }),
        static_cast<int>(settings.look));
    add("RATE", words_of(3, [](std::size_t i) { return std::string(visuals::rate_name(static_cast<visuals::Rate>(i))); }),
        static_cast<int>(settings.rate));
    auto intensity = control({"VISUALS"}, "Intensity");
    // The strip draws its 10 segments and "60%" (intensity x 10, Visuals.cpp).
    set_knob(intensity, ValueSpec{10.0f, 10.0f * visuals::intensity_steps, 60.0f, 0, Curve::linear, "%"},
             static_cast<float>(settings.intensity * 10),
             [](float v) { return std::to_string(static_cast<int>(v)) + "%"; });
    out.push_back(std::move(intensity));
    add("COLOUR",
        words_of(3, [](std::size_t i) { return std::string(visuals::colour_name(static_cast<visuals::ColourSource>(i))); }),
        static_cast<int>(settings.colour));
    add("CALM", {"OFF", "ON"}, settings.calm ? 1 : 0);
    add("ON", {"OFF", "ON"}, settings.on ? 1 : 0);
}

void add_top_bar(Controls& out, const ClickView& click)
{
    auto tempo = control({"TOP BAR"}, "Tempo");
    set_knob(tempo, ValueSpec{static_cast<float>(tempo_min), static_cast<float>(tempo_max), 120.0f, 2},
             static_cast<float>(engine::SetTransport{}.tempo_bpm), [](float v) { return tempo_text(v); });
    out.push_back(std::move(tempo));
    auto meter = control({"TOP BAR"}, "Meter");
    set_choice(meter, {meter_text(4), meter_text(3)}, 0);
    out.push_back(std::move(meter));
    auto q = control({"TOP BAR"}, "Q");
    set_choice(q,
               {std::string(launch_q_text(engine::LaunchQuantize::bar)),
                std::string(launch_q_text(engine::LaunchQuantize::beat)),
                std::string(launch_q_text(engine::LaunchQuantize::immediate))},
               0);
    out.push_back(std::move(q));
    auto click_on = control({"TOP BAR"}, "CLICK");
    set_switch(click_on, click.on);
    out.push_back(std::move(click_on));
}

void add_clip_bar(Controls& out)
{
    auto step = control({"CLIP BAR"}, "STEP");
    set_choice(step, words_of(step_cycle.size(), [](std::size_t i) { return std::string(step_name(step_cycle[i])); }), 0);
    out.push_back(std::move(step));
    auto length = control({"CLIP BAR"}, "LENGTH");
    set_choice(length, words_of(length_cycle.size(), [](std::size_t i) { return length_text(length_cycle[i] * 4, 4); }),
               -1);
    out.push_back(std::move(length));
    auto q = control({"CLIP BAR"}, "LAUNCH Q");
    set_choice(q, words_of(quantize_cycle.size(), [](std::size_t i) { return std::string(quantize_name(quantize_cycle[i])); }),
               0);
    out.push_back(std::move(q));
    auto rows = control({"CLIP BAR"}, "ROWS");
    set_choice(rows, words_of(rows_mode_count, [](std::size_t i) { return std::string(rows_mode_name(static_cast<RowsMode>(i))); }),
               -1);
    out.push_back(std::move(rows));
}

// ---------------------------------------------------------------------------
// JSON

void json_string(std::string& out, std::string_view s)
{
    out += '"';
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                static constexpr char hex[] = "0123456789abcdef";
                out += "\\u00";
                out += hex[c >> 4];
                out += hex[c & 0xF];
            } else {
                out += ch; // UTF-8 passes through
            }
        }
    }
    out += '"';
}

void json_number(std::string& out, float v)
{
    std::array<char, 32> buf{};
    const auto r = std::to_chars(buf.data(), buf.data() + buf.size(), v);
    out.append(buf.data(), r.ptr);
}

void json_strings(std::string& out, const std::vector<std::string>& list)
{
    out += '[';
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (i > 0) {
            out += ", ";
        }
        json_string(out, list[i]);
    }
    out += ']';
}

} // namespace

std::string DumpedControl::area() const
{
    std::string out;
    for (const auto& p : path) {
        if (!out.empty()) {
            out += '/';
        }
        out += p;
    }
    return out;
}

std::vector<DumpedControl> dump_controls()
{
    // A new set's engine, with no device: its defaults are what a new set,
    // a new track and a new effect have.
    engine::Engine engine;
    engine.prepare(dump_sample_rate, 512);
    ViewModel model(engine, [&engine](const engine::Command& c) { return engine.push_command(c); });
    (void)model.update(20.0);

    Controls out;
    add_track_fx(out);
    add_track_channel(out, model.track_fx_of(0));
    add_master(out, model.master_tab(), model.state().click);
    add_midi_fx(out);
    add_modulators(out);
    add_shape(out);
    add_hum(out);
    add_export(out);
    add_visuals(out);
    add_top_bar(out, model.state().click);
    add_clip_bar(out);
    // By area, then in the order on screen (the order added).
    std::stable_sort(out.begin(), out.end(),
                     [](const DumpedControl& a, const DumpedControl& b) { return a.area() < b.area(); });
    return out;
}

std::string controls_json(const std::vector<DumpedControl>& controls, std::string_view app, std::string_view version)
{
    std::string out = "{\n  \"app\": ";
    json_string(out, app);
    out += ",\n  \"version\": ";
    json_string(out, version);
    out += ",\n  \"format\": 1,\n  \"sample_rate\": ";
    json_number(out, static_cast<float>(dump_sample_rate));
    out += ",\n  \"controls\": [";
    for (std::size_t n = 0; n < controls.size(); ++n) {
        const auto& c = controls[n];
        out += n == 0 ? "\n    {" : ",\n    {";
        const auto field = [&](std::string_view name) {
            out += "\n      ";
            json_string(out, name);
            out += ": ";
        };
        field("area");
        json_string(out, c.area());
        out += ',';
        field("path");
        json_strings(out, c.path);
        out += ',';
        field("name");
        json_string(out, c.name);
        out += ',';
        if (!c.key.empty()) {
            field("key");
            json_string(out, c.key);
            out += ',';
        }
        field("kind");
        json_string(out, c.kind);
        if (!c.level.empty()) {
            out += ',';
            field("level");
            json_string(out, c.level);
        }
        if (!c.when.empty()) {
            out += ',';
            field("when");
            out += '{';
            for (std::size_t i = 0; i < c.when.size(); ++i) {
                out += i > 0 ? ", " : "";
                json_string(out, c.when[i].first);
                out += ": ";
                json_string(out, c.when[i].second);
            }
            out += '}';
        }
        if (!c.shown_for.empty()) {
            out += ',';
            field("shown_for");
            json_strings(out, c.shown_for);
        }
        if (c.range) {
            const auto& r = *c.range;
            out += ',';
            field("range");
            out += "{\"min\": ";
            json_number(out, r.min);
            out += ", \"max\": ";
            json_number(out, r.max);
            out += ", \"unit\": ";
            json_string(out, r.unit);
            out += ", \"decimals\": " + std::to_string(r.decimals) + ", \"curve\": ";
            json_string(out, r.curve);
            out += '}';
            out += ',';
            field("display");
            out += "{\"min\": ";
            json_string(out, r.min_text);
            out += ", \"max\": ";
            json_string(out, r.max_text);
            out += '}';
        }
        if (!c.choices.empty()) {
            out += ',';
            field("choices");
            json_strings(out, c.choices);
        }
        if (c.default_value || !c.default_text.empty()) {
            out += ',';
            field("default");
            out += '{';
            if (c.default_value) {
                out += "\"value\": ";
                json_number(out, *c.default_value);
                out += ", ";
            }
            out += "\"text\": ";
            json_string(out, c.default_text);
            out += '}';
        }
        out += "\n    }";
    }
    out += "\n  ]\n}\n";
    return out;
}

} // namespace pun::ui
