// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The MODULATORS editor's target list (issue #124): names per domain, values
// in units, depth <-> slider, rows from a bank (order, reasons, readouts),
// the polarity / SEL / depth / remove writes, scrolling, the layout at 1280
// and 1920 for 220 and 400, the two-step bin and MIDI learn names.

#include <pun/engine/chop_effect.hpp>
#include <pun/engine/delay_effect.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/master_limiter.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/reverb_network.hpp>
#include <pun/engine/track_compressor.hpp>
#include <pun/ui/mod_targets.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <vector>

using Catch::Approx;
using pun::engine::ModAddress;
using pun::engine::ModAssignment;
using pun::engine::ModPolarity;
using pun::engine::ModType;
using pun::ui::BottomHeight;
using pun::ui::ModRowZone;
using pun::ui::Rect;

namespace {

namespace e = pun::engine;

std::uint8_t k(e::EffectType t)
{
    return static_cast<std::uint8_t>(t);
}

std::uint8_t k(e::MidiFxType t)
{
    return static_cast<std::uint8_t>(t);
}

std::uint8_t k(ModType t)
{
    return static_cast<std::uint8_t>(t);
}

bool inside(const Rect& a, const Rect& b)
{
    return a.x >= b.x && a.y >= b.y && a.right() <= b.right() && a.bottom() <= b.bottom();
}

bool overlaps(const Rect& a, const Rect& b)
{
    return a.x < b.right() && b.x < a.right() && a.y < b.bottom() && b.y < a.bottom();
}

void render(e::Engine& engine, int blocks)
{
    std::vector<float> l(256), r(256);
    float* outputs[] = {l.data(), r.data()};
    for (int b = 0; b < blocks; ++b) {
        engine.render(nullptr, 0, outputs, 2, 256);
        e::Event ev{};
        while (engine.pop_event(ev)) {
        }
    }
}

} // namespace

TEST_CASE("mod targets: the pitch envelope's AMOUNT and DECAY are named and read in semitones and time",
          "[ui][modulators][pitch-env]")
{
    // Issue #333 (ADR 0367).
    const auto amount = e::sound_address(3, e::SoundParam::pitch_env);
    const auto decay = e::sound_address(3, e::SoundParam::pitch_decay);
    CHECK(pun::ui::mod_target_name(amount, 0) == "T04 PITCH");
    CHECK(pun::ui::mod_target_name(decay, 0) == "T04 P.DECAY");
    CHECK(pun::ui::mod_target_value_text(amount, 0, 0.75f) == "+24 ST");
    CHECK(pun::ui::mod_target_value_text(amount, 0, 0.0f) == "-48 ST");
    CHECK(pun::ui::mod_target_value_text(decay, 0, 1.0f) == "2.00 S");
}

TEST_CASE("mod targets: CHOP's controls are named, RATE and PATTERN read by name", "[ui][modulators][chop]")
{
    // Issue #337 (ADR 0369).
    using C = e::ChopEffect;
    const auto kind = static_cast<std::uint8_t>(e::EffectType::chop);
    const auto at = [](std::size_t param) { return e::track_fx_address(0, 1, param); };
    CHECK(pun::ui::track_fx_name(e::EffectType::chop) == "CHOP");
    CHECK(pun::ui::mod_target_name(at(C::rate), kind).find("RATE") != std::string::npos);
    CHECK(pun::ui::mod_target_name(at(C::swing), kind).find("SWING") != std::string::npos);
    CHECK(pun::ui::mod_target_value_text(at(C::rate), kind, 0.4f) == "1/16");
    CHECK(pun::ui::mod_target_value_text(at(C::pattern), kind, 0.0f) == "USER");
    CHECK(pun::ui::mod_target_value_text(at(C::pattern), kind, 1.0f) == C::pattern_name(8));
    CHECK(pun::ui::mod_target_value_text(at(C::depth), kind, 0.5f) == "50%");
    CHECK(pun::ui::mod_target_value_text(at(C::swing), kind, 1.0f) == "75%");
    CHECK(pun::ui::mod_offset_unit_text(at(C::rate), kind, 0.4f, 0.4f) == "1/32"); // the choice it reaches
}

TEST_CASE("mod targets: short names per domain, from the registry and the slot's type", "[ui][modulators]")
{
    using pun::ui::mod_target_name;
    // The sound and the channel, by track.
    CHECK(mod_target_name(e::sound_address(1, e::SoundParam::cutoff), 0) == "T02 CUTOFF");
    CHECK(mod_target_name(e::sound_address(1, e::SoundParam::b_offset), 0) == "T02 B OFFSET");
    CHECK(mod_target_name(e::channel_address(0, e::ChannelParam::level), 0) == "T01 LEVEL");
    CHECK(mod_target_name(e::channel_address(15, e::ChannelParam::pan), 0) == "T16 PAN");
    // TRACK FX: the type in the slot names the index; the Mix always; an
    // empty slot by number.
    CHECK(mod_target_name(e::track_fx_address(4, 1, e::DistortionEffect::drive), k(e::EffectType::distortion)) ==
          "T05 FX2 DRIVE");
    CHECK(mod_target_name(e::track_fx_address(4, 1, e::DistortionEffect::drive), k(e::EffectType::filter)) ==
          "T05 FX2 MODE");
    CHECK(mod_target_name(e::track_fx_address(4, 0, e::track_fx_mix_param), 0) == "T05 FX1 MIX");
    CHECK(mod_target_name(e::track_fx_address(6, 2, 0), 0) == "T07 FX3 P1");
    CHECK(mod_target_name(e::track_fx_address(0, 3, e::TremoloEffect::free_hz), k(e::EffectType::tremolo)) ==
          "T01 FX4 RATE");
    // MIDI FX, the track compressor.
    CHECK(mod_target_name(e::midi_fx_address(2, 0, e::ArpMidiEffect::gate), k(e::MidiFxType::arp)) == "T03 MFX1 GATE");
    CHECK(mod_target_name(e::midi_fx_address(2, 1, e::ChorderMidiEffect::vel_tilt), k(e::MidiFxType::chord)) ==
          "T03 MFX2 VEL TILT");
    CHECK(mod_target_name(e::midi_fx_address(2, 1, 4), 0) == "T03 MFX2 P5");
    CHECK(mod_target_name(e::track_comp_address(3, static_cast<std::size_t>(e::CompParam::threshold)), 0) ==
          "T04 COMP THRESH");
    // The global domains.
    // (The returns went, issue #221.) A slot REVERB by ReverbParam's names.
    CHECK(mod_target_name(e::track_fx_address(1, 5, e::ReverbEffect::size), k(e::EffectType::reverb)) ==
          "T02 FX6 SIZE");
    CHECK(mod_target_name(e::master_address(e::master_level_slot, 0), 0) == "MASTER LEVEL");
    CHECK(mod_target_name(e::master_address(e::master_comp_slot, static_cast<std::size_t>(e::CompParam::ratio)), 0) ==
          "MST COMP RATIO");
    CHECK(mod_target_name(e::master_address(e::master_limit_slot, static_cast<std::size_t>(e::LimitParam::ceiling)), 0) ==
          "LIMIT CEILING");
    // Modulator settings: the control's label in the editor, by the target
    // modulator's type.
    const auto setting = [](std::size_t m, auto s) {
        return e::modulator_setting_address(m, static_cast<std::size_t>(s));
    };
    CHECK(mod_target_name(setting(2, e::LfoSetting::free_hz), k(ModType::lfo)) == "M03 RATE");
    CHECK(mod_target_name(setting(2, e::LfoSetting::phase_deg), k(ModType::lfo)) == "M03 PHASE");
    CHECK(mod_target_name(setting(10, e::MacroSetting::value), k(ModType::macro)) == "M11 VALUE");
    CHECK(mod_target_name(setting(10, e::MacroSetting::smoothing_ms), k(ModType::macro)) == "M11 SMOOTH");
    CHECK(mod_target_name(setting(0, e::EnvSetting::attack_ms), k(ModType::env)) == "M01 ATTACK");
    CHECK(mod_target_name(e::modulator_setting_address(8, e::step_value_setting(2)), k(ModType::step)) == "M09 STEP 3");
    CHECK(mod_target_name(setting(4, e::MacroSetting::value), 0) == "M05 S1");
    // The GATE's (issue #299), the same for every type.
    for (const auto t : pun::ui::mod_editor_types) {
        CHECK(mod_target_name(setting(2, e::GateSetting::low), k(t)) == "M03 GATE LOW");
        CHECK(mod_target_name(setting(2, e::GateSetting::low_to), k(t)) == "M03 GATE LOW TO");
        CHECK(mod_target_name(setting(2, e::GateSetting::high), k(t)) == "M03 GATE HIGH");
        CHECK(mod_target_name(setting(2, e::GateSetting::high_to), k(t)) == "M03 GATE HIGH TO");
        CHECK(mod_target_name(setting(2, e::GateSetting::smooth_ms), k(t)) == "M03 GATE SMOOTH");
    }
    // SEL: the selected track instead of the pinned one; the global domains
    // ignore it.
    CHECK(mod_target_name(e::sound_address(1, e::SoundParam::cutoff), 0, true) == "SEL CUTOFF");
    CHECK(mod_target_name(e::track_comp_address(3, 0), 0, true) == "SEL COMP THRESH");
    CHECK(mod_target_name(e::master_address(e::master_level_slot, 0), 0, true) == "MASTER LEVEL");
    CHECK(pun::ui::mod_target_per_track(e::midi_fx_address(0, 0, 0)));
    CHECK_FALSE(pun::ui::mod_target_per_track(e::master_address(e::master_comp_slot, 0)));
    CHECK_FALSE(pun::ui::mod_target_per_track(setting(0, e::MacroSetting::value)));
}

TEST_CASE("mod targets: a value in the target's units; none for a choice", "[ui][modulators]")
{
    using pun::ui::mod_target_value_text;
    const auto level = e::channel_address(0, e::ChannelParam::level);
    CHECK(mod_target_value_text(level, 0, 0.0f) == "-INF");
    CHECK(mod_target_value_text(level, 0, 1.0f) == "+6.0 DB");
    const auto pan = e::channel_address(0, e::ChannelParam::pan);
    CHECK(mod_target_value_text(pan, 0, 0.5f) == "C");
    CHECK(mod_target_value_text(pan, 0, 0.3f) == "L40");
    CHECK(mod_target_value_text(pan, 0, 1.0f) == "R100");
    const auto cutoff = e::sound_address(0, e::SoundParam::cutoff);
    CHECK(mod_target_value_text(cutoff, 0, 1.0f) == "20.0K HZ");
    CHECK(mod_target_value_text(cutoff, 0, 0.0f) == "20.0 HZ");
    CHECK(mod_target_value_text(e::sound_address(0, e::SoundParam::sustain), 0, 0.62f) == "62%");
    CHECK(mod_target_value_text(e::sound_address(0, e::SoundParam::attack), 0, 1.0f) == "30.00 S");
    CHECK(mod_target_value_text(e::sound_address(0, e::SoundParam::b_offset), 0, 0.75f) == "+12 ST");
    CHECK(mod_target_value_text(e::track_comp_address(0, static_cast<std::size_t>(e::CompParam::ratio)), 0, 0.0f) ==
          "1.0:1");
    CHECK(mod_target_value_text(e::track_fx_address(0, 0, e::track_fx_mix_param), k(e::EffectType::distortion), 0.5f) ==
          "50%");
    CHECK(mod_target_value_text(e::track_fx_address(0, 1, e::DelayEffect::free_ms), k(e::EffectType::delay), 1.0f) ==
          "2.00 S");
    CHECK(mod_target_value_text(e::modulator_setting_address(1, static_cast<std::size_t>(e::LfoSetting::phase_deg)),
                                k(ModType::lfo), 0.5f) == "180 DEG");
    // The GATE's (issue #299): percent and ms, an LFO's and a NOTE's too.
    for (const auto t : pun::ui::mod_editor_types) {
        const auto gate = [](e::GateSetting s) { return e::modulator_setting_address(1, static_cast<std::size_t>(s)); };
        for (const auto s : {e::GateSetting::low, e::GateSetting::low_to, e::GateSetting::high, e::GateSetting::high_to}) {
            CHECK(mod_target_value_text(gate(s), k(t), 0.35f) == "35%");
        }
        CHECK(mod_target_value_text(gate(e::GateSetting::smooth_ms), k(t), 1.0f) == "2.00 S");
        CHECK(mod_target_value_text(gate(e::GateSetting::on), k(t), 1.0f).empty());
    }
    // Not continuous there: no value.
    CHECK(mod_target_value_text(e::track_fx_address(0, 0, e::DistortionEffect::type), k(e::EffectType::distortion), 0.5f)
              .empty());
    CHECK(mod_target_value_text(e::track_fx_address(0, 0, 0), 0, 0.5f).empty());
}

TEST_CASE("mod targets: an end <-> slider, centred on 0, in whole percent; a range's percent text", "[ui][modulators]")
{
    using namespace pun::ui;
    CHECK(mod_offset_normal(0.0f) == 0.5f);
    CHECK(mod_offset_normal(-1.0f) == 0.0f);
    CHECK(mod_offset_normal(1.0f) == 1.0f);
    CHECK(mod_offset_normal(2.0f) == 1.0f);
    CHECK(mod_offset_normal(0.25f) == Approx(0.625f));
    CHECK(mod_offset_from_normal(0.625f) == Approx(0.25f));
    CHECK(mod_offset_from_normal(0.0f) == -1.0f);
    CHECK(mod_offset_from_normal(0.5f) == 0.0f);
    CHECK(mod_offset_from_normal(0.3013f) == Approx(-0.40f)); // whole percent
    for (int p = -100; p <= 100; p += 5) {
        const float d = static_cast<float>(p) / 100.0f;
        CHECK(mod_offset_from_normal(mod_offset_normal(d)) == Approx(d).margin(1e-6));
    }
    CHECK(mod_offset_text(0.25f) == "+25%");
    CHECK(mod_offset_text(-0.4f) == "-40%");
    CHECK(mod_offset_text(0.0f) == "0%");
    CHECK(mod_offset_text(-1.0f) == "-100%");
    // Assign mode's chips (ADR 0188): one-sided as one number, else both.
    CHECK(mod_range_percent_text({0.0f, 0.25f}) == "+25%");
    CHECK(mod_range_percent_text({0.0f, -0.25f}) == "-25%");
    CHECK(mod_range_percent_text({-0.25f, 0.25f}) == "-25..+25%");
    CHECK(mod_range_percent_text({-0.1f, 0.4f}) == "-10..+40%");
    CHECK(mod_range_percent_text({0.25f, -0.25f}) == "+25..-25%");
    CHECK(mod_range_percent_text({0.3f, 0.3f}) == "+30..+30%");
}

TEST_CASE("mod targets: a range's ends in the target's units, from its base", "[ui][modulators]")
{
    using pun::ui::mod_offset_unit_text;
    using pun::ui::mod_range_unit_text;
    const auto sustain = e::sound_address(0, e::SoundParam::sustain);
    CHECK(mod_offset_unit_text(sustain, 0, 0.5f, -0.35f) == "-35%");
    CHECK(mod_offset_unit_text(sustain, 0, 0.5f, 0.25f) == "+25%");
    CHECK(mod_offset_unit_text(sustain, 0, 0.9f, 0.25f) == "+10%"); // what it reaches
    CHECK(mod_offset_unit_text(sustain, 0, 1.0f, 0.25f) == "0");    // nothing past the top
    CHECK(mod_offset_unit_text(sustain, 0, 0.5f, 0.0f) == "0");
    const auto pan = e::channel_address(0, e::ChannelParam::pan);
    CHECK(mod_offset_unit_text(pan, 0, 0.5f, 0.2f) == "R40");
    CHECK(mod_range_unit_text(pan, 0, 0.5f, {-0.1f, 0.1f}) == "L20 .. R20");
    const auto b_offset = e::sound_address(0, e::SoundParam::b_offset);
    CHECK(mod_offset_unit_text(b_offset, 0, 0.5f, 0.25f) == "+12 ST");
    CHECK(mod_offset_unit_text(b_offset, 0, 0.5f, -0.25f) == "-12 ST");
    // Hz: signed, in the readout's form.
    const auto cutoff = e::sound_address(0, e::SoundParam::cutoff);
    CHECK(mod_offset_unit_text(cutoff, 0, 0.0f, 1.0f) == "+20.0K HZ");
    CHECK(mod_offset_unit_text(cutoff, 0, 1.0f, -1.0f) == "-20.0K HZ");
    const auto mid = mod_range_unit_text(cutoff, 0, 0.5f, {-0.1f, 0.1f});
    CHECK(mid.starts_with("-"));
    CHECK(mid.find(" HZ .. +") != std::string::npos);
    CHECK(mid.ends_with(" HZ"));
    // dB: from or to -INF, the value it reaches.
    const auto level = e::channel_address(0, e::ChannelParam::level);
    CHECK(mod_offset_unit_text(level, 0, 0.0f, 1.0f) == "+6.0 DB");
    CHECK(mod_offset_unit_text(level, 0, 1.0f, -1.0f) == "-INF");
    const auto lv = mod_offset_unit_text(level, 0, 1.0f, -0.1f);
    CHECK(lv.starts_with("-"));
    CHECK(lv.ends_with(" DB"));
    // No base (before a readout), or not continuous there: percent.
    CHECK(mod_offset_unit_text(cutoff, 0, std::nullopt, 0.25f) == "+25%");
    CHECK(mod_range_unit_text(cutoff, 0, std::nullopt, {-0.25f, 0.25f}) == "-25% .. +25%");
    CHECK(mod_offset_unit_text(e::track_fx_address(0, 0, e::DistortionEffect::type), k(e::EffectType::distortion), 0.5f,
                               0.25f) == "+25%");
}

TEST_CASE("mod targets: a row's reasons, stripe and value from its readout", "[ui][modulators]")
{
    using namespace pun::ui;
    ModTargetContext c;
    c.track_count = 16;
    c.selected_track = 6;
    ModAssignment a;
    a.modulator = 0;
    a.target = e::sound_address(1, e::SoundParam::cutoff);
    a.to = 0.4f;
    // Before a readout: no value, active where the target has a spec.
    auto r = mod_target_row(a, nullptr, 0, c);
    CHECK(r.name == "T02 CUTOFF");
    CHECK(r.active);
    CHECK_FALSE(r.known);
    CHECK(r.value.empty());
    CHECK(r.per_track);
    CHECK(r.stripe == ModStripe::track);
    CHECK(r.track == 1);
    CHECK(r.range == "0 .. +40%"); // in percent before a readout (ADR 0188)
    // A readout: its value in units, the range from its base; inactive: why.
    e::ModAssignmentReadout ro;
    ro.target = a.target;
    ro.resolved = a.target;
    ro.active = true;
    ro.value = 1.0f;
    ro.base = 0.0f;
    r = mod_target_row(a, &ro, 0, c);
    CHECK(r.known);
    CHECK(r.value == "20.0K HZ");
    CHECK(r.range.starts_with("0 .. +"));
    CHECK(r.range.ends_with(" HZ"));
    ro.active = false;
    r = mod_target_row(a, &ro, 0, c);
    CHECK_FALSE(r.active);
    CHECK(r.reason == "NO SOUND");
    CHECK(r.value.empty());
    // SEL: the selected track's stripe.
    a.follow_selected = true;
    r = mod_target_row(a, nullptr, 0, c);
    CHECK(r.name == "SEL CUTOFF");
    CHECK(r.track == 6);
    // A track the engine doesn't have.
    a.follow_selected = false;
    a.target = e::channel_address(20, e::ChannelParam::level);
    CHECK(mod_target_row(a, nullptr, 0, c).reason == "NO TRACK");
    // An empty slot, a choice, a modulator's empty slot.
    a.target = e::track_fx_address(4, 1, e::DistortionEffect::drive);
    CHECK(mod_target_row(a, nullptr, 0, c).reason == "EMPTY SLOT");
    CHECK(mod_target_row(a, nullptr, k(e::EffectType::distortion), c).active);
    a.target = e::track_fx_address(4, 1, e::DistortionEffect::type);
    CHECK(mod_target_row(a, nullptr, k(e::EffectType::distortion), c).reason == "CHOICE");
    a.target = e::modulator_setting_address(3, static_cast<std::size_t>(e::MacroSetting::value));
    CHECK(mod_target_row(a, nullptr, 0, c).reason == "EMPTY SLOT");
    CHECK(mod_target_row(a, nullptr, 0, c).stripe == ModStripe::modulator);
    CHECK(mod_target_row(a, nullptr, k(ModType::lfo), c).reason == "CHOICE"); // an LFO's index 0 is its Shape
    // The global domains' stripes.
    a.target = e::master_address(e::master_level_slot, 0);
    CHECK(mod_target_row(a, nullptr, 0, c).stripe == ModStripe::master);
    CHECK_FALSE(mod_target_row(a, nullptr, 0, c).per_track);
    a.target = e::master_address(e::master_comp_slot, 0);
    CHECK(mod_target_row(a, nullptr, 0, c).stripe == ModStripe::master);
}

TEST_CASE("mod targets: rows from the bank in bank order; depth, polarity, SEL and remove write the engine",
          "[ui][modulators]")
{
    e::Engine engine;
    engine.prepare(48000.0, 512);
    pun::ui::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    const auto demo = pun::ui::parse_modulators_demo("targets");
    REQUIRE(demo);
    CHECK(demo->targets);
    CHECK(demo->selected == 0);
    pun::ui::demo_modulators_setup(model, *demo);
    (void)model.update(0.0);

    auto rows = pun::ui::mod_target_rows(model, 0);
    REQUIRE(rows.size() == 14);
    CHECK(model.modulators().targets[0] == 14);
    // The bank's three first, then the demo's, in bank order.
    std::vector<std::string> names;
    for (const auto& r : rows) {
        names.push_back(r.name);
    }
    const std::vector<std::string> expected{"T01 LEVEL",     "T02 PAN",       "T03 LEVEL",   "T02 CUTOFF",
                                            "T05 FX2 DRIVE", "MASTER LEVEL",  "M11 VALUE",   "SEL COMP THRESH",
                                            "MST COMP RATIO", "T03 MFX1 GATE", "T07 FX3 P1",  "T05 FX2 TYPE",
                                            "MST COMP MAKEUP", "LIMIT CEILING"};
    CHECK(names == expected);
    CHECK(rows[10].reason == "EMPTY SLOT");
    CHECK(rows[11].reason == "CHOICE");
    for (std::size_t i = 0; i < rows.size(); ++i) {
        CHECK(rows[i].active == (i != 10 && i != 11));
        CHECK_FALSE(rows[i].known); // no readout yet
    }
    CHECK(pun::ui::mod_range_of(rows[0].assignment) == e::ModRange{-0.25f, 0.25f}); // an LFO's default
    CHECK(pun::ui::mod_range_of(rows[3].assignment) == e::ModRange{-0.1f, 0.4f});   // lopsided
    CHECK(pun::ui::mod_range_of(rows[6].assignment) == e::ModRange{0.0f, 0.5f});    // one-sided
    CHECK(rows[5].assignment.to == Approx(-0.3f));                                   // inverted
    CHECK(rows[5].assignment.from == Approx(0.3f));
    CHECK(rows[7].assignment.follow_selected);
    // Other modulators keep their own rows.
    CHECK(pun::ui::mod_target_rows(model, 8).size() == 4);
    CHECK(pun::ui::mod_target_rows(model, 5).empty());

    // A readout: the active rows show their value in units.
    render(engine, 4);
    (void)model.update(20.0);
    rows = pun::ui::mod_target_rows(model, 0);
    REQUIRE(rows.size() == 14);
    CHECK(rows[0].known);
    CHECK_FALSE(rows[0].value.empty());
    CHECK(rows[0].value.find("DB") != std::string::npos);
    CHECK_FALSE(rows[1].value.empty()); // T02 PAN: "C", "L12", ...
    CHECK(rows[4].value.find("DB") != std::string::npos); // DRIVE
    CHECK(rows[10].reason == "EMPTY SLOT");
    CHECK(rows[11].reason == "CHOICE");

    // Depth: the engine's assignment changes, in place.
    // M1's row i in the engine's bank.
    const auto m1 = [&](std::size_t i) {
        std::vector<ModAssignment> out;
        for (const auto& x : engine.modulation().assignments()) {
            if (x.modulator == 0) {
                out.push_back(x);
            }
        }
        return out.at(i);
    };
    using pun::ui::ModHandle;
    REQUIRE(pun::ui::set_mod_target_range(model, 0, 3, {-0.2f, 0.6f}));
    CHECK(pun::ui::mod_range_of(m1(3)) == e::ModRange{-0.2f, 0.6f});
    CHECK(pun::ui::mod_range_of(pun::ui::mod_target_rows(model, 0)[3].assignment) == e::ModRange{-0.2f, 0.6f});
    CHECK(pun::ui::set_mod_target_range(model, 0, 3, {-7.0f, 7.0f})); // clamped
    CHECK(pun::ui::mod_range_of(m1(3)) == e::ModRange{-1.0f, 1.0f});
    CHECK(pun::ui::set_mod_target_range(model, 0, 3, {0.333f, -0.126f})); // whole percent, inverted
    CHECK(m1(3).from == Approx(0.33f));
    CHECK(m1(3).to == Approx(-0.13f));
    CHECK_FALSE(pun::ui::set_mod_target_range(model, 0, 14, {0.0f, 0.5f})); // no such row
    // One end, the other kept.
    REQUIRE(pun::ui::set_mod_target_end(model, 0, 3, ModHandle::from, -0.5f));
    CHECK(pun::ui::mod_range_of(m1(3)) == e::ModRange{-0.5f, -0.13f});
    REQUIRE(pun::ui::set_mod_target_end(model, 0, 3, ModHandle::to, 0.4f));
    CHECK(pun::ui::mod_range_of(m1(3)) == e::ModRange{-0.5f, 0.4f});
    // 0 / 0 isn't written: the row stays (the bin removes).
    REQUIRE(pun::ui::set_mod_target_range(model, 0, 0, {0.0f, 0.1f}));
    CHECK_FALSE(pun::ui::set_mod_target_end(model, 0, 0, ModHandle::to, 0.0f));
    CHECK_FALSE(pun::ui::set_mod_target_range(model, 0, 0, {0.001f, -0.002f})); // 0 / 0 in whole percent
    CHECK(pun::ui::mod_range_of(m1(0)) == e::ModRange{0.0f, 0.1f});
    CHECK(pun::ui::mod_target_rows(model, 0).size() == 14);
    REQUIRE(pun::ui::set_mod_target_range(model, 0, 0, {-0.25f, 0.25f}));
    // SEL: the assignment with the flag replaces it, at the bank's end;
    // global domains refuse.
    const auto cutoff = pun::ui::mod_target_rows(model, 0)[3].assignment;
    REQUIRE(pun::ui::toggle_mod_target_sel(model, 0, 3));
    rows = pun::ui::mod_target_rows(model, 0);
    REQUIRE(rows.size() == 14);
    CHECK(rows.back().name == "SEL CUTOFF");
    CHECK(pun::ui::mod_range_of(rows.back().assignment) == pun::ui::mod_range_of(cutoff));
    CHECK(rows[3].name == "T05 FX2 DRIVE");
    CHECK_FALSE(pun::ui::toggle_mod_target_sel(model, 0, 4)); // MASTER LEVEL
    REQUIRE(pun::ui::toggle_mod_target_sel(model, 0, 13));     // back off
    CHECK(pun::ui::mod_target_rows(model, 0).back().name == "T02 CUTOFF");
    // Remove: that one only.
    REQUIRE(pun::ui::remove_mod_target(model, 0, 0));
    rows = pun::ui::mod_target_rows(model, 0);
    REQUIRE(rows.size() == 13);
    CHECK(rows[0].name == "T02 PAN");
    CHECK(model.modulators().targets[0] == 13);
    CHECK_FALSE(pun::ui::remove_mod_target(model, 0, 13));

    // MIDI learn's FROM / TO by row of the selected modulator.
    pun::ui::ModulatorsUi ui;
    ui.select(0);
    pun::ui::ModAction a;
    a.kind = pun::ui::ModAction::Kind::target;
    a.row = 1;
    const auto row1 = [&] { return pun::ui::mod_target_rows(model, 0)[1].assignment; };
    const float from1 = row1().from;
    REQUIRE(pun::ui::perform_mod_target_value(model, ui, a, 0.0f)); // TO by default
    CHECK(row1().to == -1.0f);
    CHECK(row1().from == from1);
    CHECK(pun::ui::mod_target_normal(model, ui, a) == Approx(0.0f));
    REQUIRE(pun::ui::perform_mod_target_value(model, ui, a, 0.75f));
    CHECK(row1().to == Approx(0.5f));
    a.handle = ModHandle::from;
    REQUIRE(pun::ui::perform_mod_target_value(model, ui, a, 0.4f));
    CHECK(row1().from == Approx(-0.2f));
    CHECK(row1().to == Approx(0.5f));
    CHECK(pun::ui::mod_target_normal(model, ui, a) == Approx(0.4f));
    a.row = 40;
    CHECK_FALSE(pun::ui::perform_mod_target_value(model, ui, a, 0.5f));
    CHECK_FALSE(pun::ui::mod_target_normal(model, ui, a));
    ui.select(5); // M6 has none
    a.row = 0;
    CHECK_FALSE(pun::ui::mod_target_normal(model, ui, a));
}

TEST_CASE("mod targets: the demo readouts follow the outputs", "[ui][modulators]")
{
    pun::ui::ViewModel::ModulatorsView v;
    ModAssignment a;
    a.modulator = 2;
    a.target = e::channel_address(0, e::ChannelParam::level);
    a.from = 0.0f;
    a.to = 0.5f;
    v.list.push_back(a);
    a.target = e::track_fx_address(0, 0, 0); // an empty slot
    v.list.push_back(a);
    v.output[2] = 1.0f;
    v.sounding[2] = true;
    pun::ui::demo_mod_readouts(v, [](const ModAddress&) { return std::uint8_t{0}; }, 0);
    REQUIRE(v.readouts.size() == 2);
    CHECK(v.readouts[0].active);
    CHECK(v.readouts[0].value == Approx(std::min(1.0f, v.readouts[0].base + 0.5f)));
    CHECK_FALSE(v.readouts[1].active);
    CHECK(pun::ui::find_mod_readout(v, v.list[0]) == &v.readouts[0]);
}

TEST_CASE("mod targets: scrolling and paging keep the first row in range; a new selection starts at the top",
          "[ui][modulators]")
{
    pun::ui::ModulatorsUi ui;
    CHECK(ui.target_first() == 0);
    ui.scroll_targets(2, 10, 3);
    CHECK(ui.target_first() == 2);
    ui.scroll_targets(20, 10, 3);
    CHECK(ui.target_first() == 7); // the last 3
    ui.scroll_targets(-3, 10, 3);
    CHECK(ui.target_first() == 4);
    ui.scroll_targets(-30, 10, 3);
    CHECK(ui.target_first() == 0);
    // Paging: 3 at a time, the last page ending on the last row, then the top.
    ui.page_targets(10, 3);
    CHECK(ui.target_first() == 3);
    ui.page_targets(10, 3);
    CHECK(ui.target_first() == 6);
    ui.page_targets(10, 3);
    CHECK(ui.target_first() == 7);
    ui.page_targets(10, 3);
    CHECK(ui.target_first() == 0);
    ui.page_targets(2, 3); // all fit
    CHECK(ui.target_first() == 0);
    // The list shrinks.
    ui.scroll_targets(7, 10, 3);
    ui.clamp_targets(5, 3);
    CHECK(ui.target_first() == 2);
    ui.clamp_targets(2, 3);
    CHECK(ui.target_first() == 0);
    // Another modulator: from the top; the same one keeps it.
    ui.scroll_targets(4, 10, 3);
    ui.select(0);
    CHECK(ui.target_first() == 4);
    ui.select(3);
    CHECK(ui.target_first() == 0);
    // The pager's text.
    CHECK(pun::ui::mod_target_pager_text(0, 3, 14) == "1-3 OF 14");
    CHECK(pun::ui::mod_target_pager_text(11, 3, 14) == "12-14 OF 14");
    CHECK(pun::ui::mod_target_pager_text(0, 3, 3).empty());
    CHECK(pun::ui::mod_target_pager_text(0, 0, 3).empty());
    // The TARGETS toggle.
    CHECK_FALSE(ui.targets_open());
    ui.toggle_targets();
    CHECK(ui.targets_open());
}

TEST_CASE("mod targets: the list's place at 1280 / 1920 for 220 / 400, its rows and their zones", "[ui][modulators]")
{
    using namespace pun::ui;
    namespace mt = pun::ui::mod_targets;
    struct Case {
        int width;
        BottomHeight height;
        ModType type;
        bool beside;
        std::size_t fit;
    };
    const std::vector<Case> cases{
        {1736, BottomHeight::normal, ModType::lfo, true, 3},   {1736, BottomHeight::grown, ModType::lfo, true, 7},
        {1736, BottomHeight::normal, ModType::env, true, 3},   {1736, BottomHeight::grown, ModType::env, true, 7},
        {1736, BottomHeight::normal, ModType::step, true, 3},  {1736, BottomHeight::grown, ModType::step, true, 7},
        {1096, BottomHeight::grown, ModType::lfo, false, 3},   {1096, BottomHeight::grown, ModType::step, false, 3},
        {1096, BottomHeight::normal, ModType::lfo, false, 3},  {1096, BottomHeight::normal, ModType::step, false, 3},
    };
    for (const auto& c : cases) {
        CAPTURE(c.width, static_cast<int>(c.height), static_cast<int>(c.type));
        const auto tab = layout_modulators(c.width, c.height, 0);
        const auto E = layout_mod_editor(tab.editor, c.height, c.type);
        const bool swap = c.width == 1096 && c.height == BottomHeight::normal;
        // 1280 x 220: no place; the TARGETS toggle swaps the body for it.
        CHECK(E.targets.empty() == swap);
        CHECK(E.targets_swap.empty() == !swap);
        const Rect place = swap ? E.targets_swap : E.targets;
        CHECK(inside(place, E.area));
        if (swap) {
            CHECK(place.w == E.area.w);
            CHECK(place.y == E.controls.y);
            CHECK(place.bottom() == E.area.bottom());
        } else if (c.beside) {
            CHECK(place.x > (c.type == ModType::step ? E.grid.right() : E.controls.right()));
            CHECK(place.w >= (c.type == ModType::step ? mods::targets_step_w : mods::targets_min_w));
        } else {
            CHECK(place.y > E.controls.bottom());
            CHECK(place.w == E.area.w);
        }
        if (!swap) {
            CHECK_FALSE(overlaps(place, E.controls));
            CHECK_FALSE(overlaps(place, E.scope));
            CHECK_FALSE(overlaps(place, E.grid));
        }
        const auto L = layout_mod_target_list(place);
        CHECK(L.fit == c.fit);
        CHECK(L.head.h == mt::head_h);
        CHECK(inside(L.pager, L.head));
        for (std::size_t i = 0; i < L.fit; ++i) {
            CHECK(inside(L.row[i], place));
            CHECK(L.row[i].h == mt::row_h);
            // SEL at 400 only; every part inside the row, none overlapping.
            const bool sel = c.height == BottomHeight::grown;
            const auto R = layout_mod_target_row(L.row[i], sel);
            std::vector<Rect> parts{R.stripe, R.slider, R.bin};
            if (sel) {
                parts.push_back(R.sel);
            } else {
                CHECK(R.sel.empty());
            }
            for (std::size_t a = 0; a < parts.size(); ++a) {
                CHECK(inside(parts[a], L.row[i]));
                for (std::size_t b = a + 1; b < parts.size(); ++b) {
                    CHECK_FALSE(overlaps(parts[a], parts[b]));
                }
            }
            CHECK(R.slider.w >= mt::slider_min_w);
            CHECK(R.slider.h >= 40); // the range slider's zone: the row's height (ADR 0188)
            CHECK(R.bin.w == mt::toggle_w);
            CHECK(R.bin.h >= 40);
            CHECK(inside(R.text, R.slider));
            CHECK(inside(R.bar, R.slider));
            // The track and the value right of it, in the bar line; the
            // handles' half width stays inside the slider at -100 / +100%.
            CHECK(inside(R.track, R.bar));
            CHECK(inside(R.value, R.bar));
            CHECK_FALSE(overlaps(R.track, R.value));
            CHECK(R.track.w >= 80);
            CHECK(mod_range_x(R.track, -1.0f) - mt::handle_w / 2 >= R.slider.x);
            CHECK(mod_range_x(R.track, 1.0f) + mt::handle_w / 2 < R.value.x);
            CHECK(R.check == R.bin);
            if (sel) {
                CHECK(R.cross == R.sel);
            } else {
                // No SEL: the cross over the slider zone's right end, left of the bin.
                CHECK(R.cross.w == mt::toggle_w);
                CHECK(R.cross.right() < R.bin.x);
                CHECK(inside(R.cross, L.row[i]));
            }
        }
        for (std::size_t i = L.fit; i < mt::max_rows; ++i) {
            CHECK(L.row[i].empty());
        }
    }
    // Zones: the slider, SEL, the bin; armed, the cross and the check.
    const auto R = layout_mod_target_row({0, 0, 300, 44}, true);
    const auto centre = [](const Rect& r) { return std::pair<int, int>{r.x + r.w / 2, r.y + r.h / 2}; };
    const auto zone_of = [&](const ModTargetRowLayout& L, const Rect& r, bool armed) {
        const auto [x, y] = centre(r);
        return mod_target_row_zone(L, armed, x, y);
    };
    const auto zone = [&](const Rect& r, bool armed) { return zone_of(R, r, armed); };
    CHECK(zone(R.slider, false) == ModRowZone::slider);
    CHECK(zone(R.stripe, false) == ModRowZone::slider);
    CHECK(zone(R.track, false) == ModRowZone::slider);
    CHECK(zone(R.value, false) == ModRowZone::slider);
    CHECK(zone(R.sel, false) == ModRowZone::sel);
    CHECK(zone(R.bin, false) == ModRowZone::bin);
    CHECK(zone(R.sel, true) == ModRowZone::cross);
    CHECK(zone(R.bin, true) == ModRowZone::check);
    CHECK(zone(R.slider, true) == ModRowZone::slider);
    CHECK(mod_target_row_zone(R, false, 500, 10) == ModRowZone::none);
    // Without SEL: armed, the cross takes the slider's right end.
    const auto N = layout_mod_target_row({0, 0, 300, 44}, false);
    CHECK(zone_of(N, N.cross, false) == ModRowZone::slider);
    CHECK(zone_of(N, N.cross, true) == ModRowZone::cross);
    CHECK(zone_of(N, N.bin, true) == ModRowZone::check);
    // SEL shows at 400 for a per-track target.
    ModTargetRow row;
    row.per_track = true;
    CHECK(mod_target_sel_shown(BottomHeight::grown, row));
    CHECK_FALSE(mod_target_sel_shown(BottomHeight::normal, row));
    row.per_track = false;
    CHECK_FALSE(mod_target_sel_shown(BottomHeight::grown, row));
    // An empty place: nothing.
    CHECK(layout_mod_target_list({}).fit == 0);
}

TEST_CASE("mod targets: the range slider's handles: where they are, what a press grabs, how a drag moves",
          "[ui][modulators]")
{
    using namespace pun::ui;
    namespace mt = pun::ui::mod_targets;
    using G = ModRangeGrab;
    const Rect track{10, 20, 201, 12}; // 200 px: 1 px per 1%
    CHECK(mod_range_x(track, -1.0f) == 10);
    CHECK(mod_range_x(track, 0.0f) == 110);
    CHECK(mod_range_x(track, 1.0f) == 210);
    CHECK(mod_range_x(track, 0.25f) == 135);
    CHECK(mod_range_x(track, 5.0f) == 210); // clamped

    // -25..+25%: the handles at 85 and 135.
    const e::ModRange r{-0.25f, 0.25f};
    CHECK(mod_range_grab(track, r, 85) == G::from);
    CHECK(mod_range_grab(track, r, 85 - mt::grab_px) == G::from); // the reach each side
    CHECK(mod_range_grab(track, r, 85 + mt::grab_px) == G::from);
    CHECK(mod_range_grab(track, r, 135 - mt::grab_px) == G::to);
    CHECK(mod_range_grab(track, r, 110) == G::both);              // between them, out of reach
    CHECK(mod_range_grab(track, r, 0) == G::from);                // outside: the nearer
    CHECK(mod_range_grab(track, r, 400) == G::to);
    // Close handles: the nearer one; half way, TO.
    const e::ModRange close{0.0f, 0.1f}; // 110 and 120
    CHECK(mod_range_grab(track, close, 112) == G::from);
    CHECK(mod_range_grab(track, close, 118) == G::to);
    CHECK(mod_range_grab(track, close, 115) == G::to);
    // On one place: TO right of it (and on it), FROM left.
    const e::ModRange one{0.3f, 0.3f};
    CHECK(mod_range_grab(track, one, 140) == G::to);
    CHECK(mod_range_grab(track, one, 141) == G::to);
    CHECK(mod_range_grab(track, one, 139) == G::from);
    // Inverted: FROM right of TO; between them still both.
    const e::ModRange inv{0.5f, -0.5f}; // 160 and 60
    CHECK(mod_range_grab(track, inv, 160) == G::from);
    CHECK(mod_range_grab(track, inv, 60) == G::to);
    CHECK(mod_range_grab(track, inv, 110) == G::both);
    CHECK(mod_range_grab({}, r, 85) == G::none);

    // A drag: relative, 1 px per 1% here, whole percent, each end clamped.
    CHECK(mod_range_drag(track, r, G::to, 15) == e::ModRange{-0.25f, 0.4f});
    CHECK(mod_range_drag(track, r, G::from, -30) == e::ModRange{-0.55f, 0.25f});
    CHECK(mod_range_drag(track, r, G::from, 900) == e::ModRange{1.0f, 0.25f}); // crossed: inverted
    CHECK(mod_range_drag(track, r, G::to, -900) == e::ModRange{-0.25f, -1.0f});
    CHECK(mod_range_drag(track, r, G::to, 40, true) == e::ModRange{-0.25f, 0.35f}); // fine: a quarter
    // Both: the width kept, stopped at the ends.
    CHECK(mod_range_drag(track, r, G::both, 30) == e::ModRange{0.05f, 0.55f});
    CHECK(mod_range_drag(track, r, G::both, 300) == e::ModRange{0.5f, 1.0f});
    CHECK(mod_range_drag(track, r, G::both, -300) == e::ModRange{-1.0f, -0.5f});
    CHECK(mod_range_drag(track, inv, G::both, 100) == e::ModRange{1.0f, 0.0f});
    CHECK(mod_range_drag(track, r, G::none, 30) == r);
    // A wider track: 2 px per 1%.
    const Rect wide{0, 0, 401, 12};
    CHECK(mod_range_drag(wide, r, G::to, 20) == e::ModRange{-0.25f, 0.35f});

    // A handle's rect: grab_px each side, the zone's height, inside the zone.
    const Rect zone{4, 2, 230, 42};
    const auto hr = mod_range_handle_rect(track, zone, 0.25f);
    CHECK(hr.x == 135 - mt::grab_px);
    CHECK(hr.w == 2 * mt::grab_px + 1);
    CHECK(hr.y == zone.y);
    CHECK(hr.h == zone.h);
    const auto edge = mod_range_handle_rect(track, zone, -1.0f);
    CHECK(edge.x == zone.x);
    // Learn's halves: split half way between the handles, each its side.
    auto h = mod_range_learn_halves(track, zone, r);
    CHECK(h.from.x == zone.x);
    CHECK(h.from.right() == 110);
    CHECK(h.to.x == 110);
    CHECK(h.to.right() == zone.right());
    h = mod_range_learn_halves(track, zone, inv);
    CHECK(h.to.x == zone.x);
    CHECK(h.from.right() == zone.right());
    h = mod_range_learn_halves(track, zone, one);
    CHECK(h.from.right() == 140);
    CHECK(h.to.x == 140);
}

TEST_CASE("mod targets: the two-step bin, one row at a time", "[ui][modulators]")
{
    pun::ui::ModTargetBin bin;
    CHECK_FALSE(bin.armed());
    bin.arm(3, 0.0);
    REQUIRE(bin.armed());
    CHECK(*bin.armed() == 3);
    CHECK_FALSE(bin.confirm(2, 10.0)); // another row's check: nothing
    CHECK(*bin.armed() == 3);
    bin.arm(5, 20.0); // another row's bin takes it over
    CHECK(*bin.armed() == 5);
    CHECK(bin.confirm(5, 30.0));
    CHECK_FALSE(bin.armed());
    CHECK_FALSE(bin.confirm(5, 40.0)); // once
    bin.arm(1, 100.0);
    bin.cancel();
    CHECK_FALSE(bin.armed());
    bin.arm(1, 100.0);
    CHECK_FALSE(bin.update(3000.0));
    CHECK(bin.update(4200.0)); // 4 s: back to the bin
    CHECK_FALSE(bin.armed());
    CHECK_FALSE(bin.confirm(1, 4300.0));
}

TEST_CASE("mod targets: learn names for the rows' FROM / TO and the TARGETS toggle; old depths are TO",
          "[ui][modulators]")
{
    using namespace pun::ui;
    ModAction a;
    a.kind = ModAction::Kind::target;
    a.row = 0;
    CHECK(a.handle == ModHandle::to);
    CHECK(mod_action_name(a) == "mod_sel_target_01_to");
    a.handle = ModHandle::from;
    CHECK(mod_action_name(a) == "mod_sel_target_01_from");
    a.row = 13;
    CHECK(mod_action_name(a) == "mod_sel_target_14_from");
    a.row = 119;
    a.handle = ModHandle::to;
    CHECK(mod_action_name(a) == "mod_sel_target_120_to");
    for (const auto h : {ModHandle::from, ModHandle::to}) {
        a.handle = h;
        for (const std::size_t row : {0u, 6u, 13u, 99u, 119u, 255u}) {
            a.row = row;
            const auto parsed = parse_mod_action(mod_action_name(a));
            REQUIRE(parsed);
            CHECK(*parsed == a);
            CHECK(is_mod_value_action(mod_action_name(a)));
        }
    }
    // A mapping saved before ADR 0188: _depth is TO.
    const auto old = parse_mod_action("mod_sel_target_05_depth");
    REQUIRE(old);
    CHECK(old->kind == ModAction::Kind::target);
    CHECK(old->row == 4);
    CHECK(old->handle == ModHandle::to);
    CHECK(is_mod_value_action("mod_sel_target_05_depth"));
    CHECK_FALSE(parse_mod_action("mod_sel_target_00_to"));
    CHECK_FALSE(parse_mod_action("mod_sel_target_1_from"));
    CHECK_FALSE(parse_mod_action("mod_sel_target_257_to"));
    CHECK_FALSE(parse_mod_action("mod_sel_target_01_bin"));
    CHECK_FALSE(parse_mod_action("mod_sel_target_01_"));
    // The mapping file's names move to _to, once; other bindings stay.
    e::Mapping mapping;
    mapping.bindings.push_back({"midi:*:cc:21", e::app_value_action("mod_sel_target_05_depth")});
    mapping.bindings.push_back({"midi:*:cc:22", e::app_value_action("mod_sel_target_06_from")});
    mapping.bindings.push_back({"midi:*:cc:23", e::app_value_action("trackfx_fx1_depth")}); // a TRACK FX knob
    mapping.bindings.push_back({"midi:*:cc:24", e::app_action("mod_sel_target_bad_depth")});
    CHECK(migrate_mod_depth_actions(mapping) == 1);
    CHECK(mapping.bindings[0].action.app == "mod_sel_target_05_to");
    CHECK(mapping.bindings[0].action.type == e::ActionType::app);
    CHECK(mapping.bindings[1].action.app == "mod_sel_target_06_from");
    CHECK(mapping.bindings[2].action.app == "trackfx_fx1_depth");
    CHECK(mapping.bindings[3].action.app == "mod_sel_target_bad_depth");
    CHECK(migrate_mod_depth_actions(mapping) == 0);
    ModAction t;
    t.kind = ModAction::Kind::targets;
    CHECK(mod_action_name(t) == "mod_targets");
    REQUIRE(parse_mod_action("mod_targets"));
    CHECK(parse_mod_action("mod_targets")->kind == ModAction::Kind::targets);
    CHECK_FALSE(is_mod_value_action("mod_targets"));
    // A learned press toggles it.
    e::Engine engine;
    engine.prepare(48000.0, 512);
    ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    ModulatorsUi ui;
    CHECK_FALSE(perform_mod_action(model, ui, t));
    CHECK(ui.targets_open());
    CHECK_FALSE(perform_mod_action(model, ui, a)); // FROM / TO are value actions
    CHECK_FALSE(perform_mod_value(model, a, 0.5f)); // needs the tab's selection
}
