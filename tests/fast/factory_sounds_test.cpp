// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Factory sounds (issue #182, ADR 0208): the built-in library loads through
// the set file's track readers and every sound comes through the clamp as
// it is written; what a sound sets on a track (the instrument, both chains,
// its modulators in free slots only) and the picker's model; apply, and
// putting the sound before back through the view model, leave the track
// exactly as it was.

#include "FactorySounds.h"

#include <pun/engine/engine.hpp>
#include <pun/engine/mod_params.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/factory_sounds.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>
#include <sstream>
#include <string>

namespace u = pun::ui;
namespace e = pun::engine;

namespace {

const std::vector<u::FactorySound>& lib()
{
    return pun::app::factory_sounds();
}

const u::FactorySound& named(std::string_view name)
{
    const auto it = std::find_if(lib().begin(), lib().end(), [name](const auto& s) { return s.name == name; });
    REQUIRE(it != lib().end());
    return *it;
}

bool has_fx(const u::FactorySound& s, e::EffectType type)
{
    return std::any_of(s.fx.slots.begin(), s.fx.slots.end(), [type](const auto& x) { return x.type == type; });
}

bool has_glide(const u::FactorySound& s)
{
    return std::any_of(s.midi_fx.slots.begin(), s.midi_fx.slots.end(),
                       [](const auto& x) { return x.type == e::MidiFxType::glide; });
}

e::ModulatorSettings macro() { return e::default_modulator_settings(e::ModType::macro); }

// A sound with an LFO (VELVET HAZE: one LFO on the cutoff).
const u::FactorySound& with_lfo()
{
    return named("VELVET HAZE");
}

} // namespace

TEST_CASE("factory sounds: the built-in library loads, 36 sounds in six families, original short names",
          "[ui][sounds]")
{
    std::string reason;
    const auto read = pun::app::read_factory_sounds(pun::app::factory_sounds_json(), &reason);
    CHECK(reason.empty()); // nothing skipped
    REQUIRE(read == lib());
    CHECK(lib().size() >= 34);
    CHECK(lib().size() <= 38);
    std::set<std::string> names;
    for (const auto& s : lib()) {
        INFO(s.name);
        CHECK(names.insert(s.name).second); // unique
        CHECK(!s.name.empty());
        CHECK(s.name.size() <= u::factory_name_max);
        CHECK(std::all_of(s.name.begin(), s.name.end(), [](char c) {
            return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ';
        }));
        CHECK(s.track.a.osc.on()); // every sound is made in code: an oscillator, no sample
        CHECK(s.track.a.audio == nullptr);
        CHECK_FALSE(s.track.tape.on);
        CHECK(s.modulators.size() <= 2);
    }
    for (const auto f : u::sound_families) {
        INFO(u::sound_family_name(f));
        const auto n = std::count_if(lib().begin(), lib().end(), [f](const auto& s) { return s.family == f; });
        CHECK(n >= (f == u::SoundFamily::instruments ? 4 : 5));
        CHECK(n <= 8);
    }
    // Issue #246: the INSTRUMENTS built in, each in its row (group); the
    // other families have none.
    for (const auto& s : lib()) {
        INFO(s.name);
        if (s.family == u::SoundFamily::instruments) {
            CHECK(std::find(u::instrument_groups.begin(), u::instrument_groups.end(), s.group) !=
                  u::instrument_groups.end());
        } else {
            CHECK(s.group.empty());
        }
    }
    CHECK(named("DRAWBAR ORGAN").group == "organs");
    CHECK(named("COMBO ORGAN").group == "organs");
    CHECK(named("CHOIR AAH").group == "choir");
    CHECK(named("CHOIR OOH").group == "choir");
    for (const auto* name : {"DRAWBAR ORGAN", "COMBO ORGAN"}) {
        // Instant, full sustain, the rotary's TREMOLO or AUTOPAN.
        const auto& s = named(name);
        INFO(name);
        CHECK(s.family == u::SoundFamily::instruments);
        CHECK(s.track.amp.attack_seconds <= 0.005);
        CHECK(s.track.amp.sustain_level == 1.0f);
        CHECK((has_fx(s, e::EffectType::tremolo) || has_fx(s, e::EffectType::autopan)));
    }
    CHECK(named("DRAWBAR ORGAN").track.a.osc.wave == e::OscWave::sine);
    CHECK(named("DRAWBAR ORGAN").track.fm.on());
    for (const auto* name : {"CHOIR AAH", "CHOIR OOH"}) {
        // A detuned SAW pair, slow in, EQ formants, a REVERB, an LFO on pitch.
        const auto& s = named(name);
        INFO(name);
        CHECK(s.family == u::SoundFamily::instruments);
        CHECK(s.track.a.osc.wave == e::OscWave::saw);
        CHECK(s.track.b.osc.wave == e::OscWave::saw);
        CHECK(s.track.a.osc.cents != s.track.b.osc.cents);
        CHECK(s.track.amp.attack_seconds >= 0.3);
        // Three bells at the formants, a fourth cutting the dip between F1 and F2.
        CHECK(std::count_if(s.fx.slots.begin(), s.fx.slots.end(),
                            [](const auto& x) { return x.type == e::EffectType::eq; }) == 4);
        CHECK(has_fx(s, e::EffectType::reverb));
        REQUIRE(s.modulators.size() == 1);
        CHECK(s.modulators[0].type == e::ModType::lfo);
        CHECK(std::all_of(s.assignments.begin(), s.assignments.end(), [](const e::ModAssignment& a) {
            return a.target.domain == e::ModDomain::sound &&
                   (a.target.param == static_cast<std::uint8_t>(e::SoundParam::a_cents) ||
                    a.target.param == static_cast<std::uint8_t>(e::SoundParam::b_cents));
        }));
    }
    CHECK(u::factory_sound_tags(named("CHOIR AAH")) == "SAW+SAW  LP  EQ  REVERB  LFO");
    CHECK(u::factory_sound_tags(named("DRAWBAR ORGAN")) == "SINE+SINE  FM  TREM  PAN");
    // The leads are mono with GLIDE; at least three dark, thick, driven
    // basses (detuned SAWs or SAW + a sub SQUARE an octave down, a resonant
    // LP with its envelope, DISTORTION, GLIDE) and two FM basses.
    std::size_t goth = 0;
    std::size_t fm_basses = 0;
    for (const auto& s : lib()) {
        if (s.family == u::SoundFamily::leads) {
            INFO(s.name);
            CHECK(has_glide(s));
        }
        if (s.family != u::SoundFamily::basses) {
            continue;
        }
        const auto& t = s.track;
        const bool saws = t.a.osc.wave == e::OscWave::saw &&
                          (t.b.osc.wave == e::OscWave::saw || (t.b.osc.wave == e::OscWave::square && t.b.osc.oct < t.a.osc.oct));
        const bool lp = t.filter.type == e::FilterType::low_pass && t.filter.resonance >= 0.3f && t.filter.env_octaves > 1.0;
        if (saws && lp && has_fx(s, e::EffectType::distortion) && has_glide(s)) {
            ++goth;
        }
        if (t.fm.on() && t.fm.amount >= 1.0) {
            ++fm_basses;
        }
    }
    CHECK(goth >= 3);
    CHECK(fm_basses >= 2);
    CHECK(u::factory_sound_tags(named("VOID BASS")) == "SAW+SAW  LP  FM  DIST  GLIDE");
}

TEST_CASE("factory sounds: every sound comes through the clamp as written, and the file on disk is the built-in one",
          "[ui][sounds]")
{
    for (const auto& s : lib()) {
        INFO(s.name);
        auto track = s.track;
        e::clamp_set_track(track);
        CHECK(track == s.track);
        e::SetChannel channel;
        channel.fx = s.fx;
        channel.midi_fx = s.midi_fx;
        auto clamped = channel;
        e::clamp_set_channel(clamped);
        CHECK(clamped == channel);
        // Its modulators and their assignments are all there (none dropped).
        const auto plan = u::plan_factory_sound(s, 0, u::TrackSound{});
        CHECK(plan.dropped == 0);
        auto bank = plan.sound.modulators;
        e::clamp_set_modulators(bank);
        CHECK(bank == plan.sound.modulators);
        CHECK(plan.sound.modulators.assignments.size() == s.assignments.size());
    }
#ifdef PUN_ASSETS_DIR
    std::ifstream in(PUN_ASSETS_DIR "/sounds/factory-sounds.json", std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    CHECK(text.str() == pun::app::factory_sounds_json());
#endif
    // A broken or newer library reads as nothing, with its reason.
    std::string reason;
    CHECK(pun::app::read_factory_sounds("{ not json", &reason).empty());
    CHECK(reason == pun::platform::set_reason::broken_json);
    CHECK(pun::app::read_factory_sounds(R"({"format": 99, "sounds": []})", &reason).empty());
    CHECK(reason == pun::platform::set_reason::newer_version);
    // An unknown family, or a sound without one, is skipped and named.
    const auto some = pun::app::read_factory_sounds(
        R"({"format": 1, "sounds": [{"name": "A", "family": "polkas", "tracks": [{"a": {"osc": {"wave": "saw"}}}]},
                                     {"name": "B", "family": "pads", "tracks": [{"a": {"osc": {"wave": "saw"}}}]},
                                     {"name": "C", "family": "pads", "tracks": [{}]}]})",
        &reason);
    REQUIRE(some.size() == 1);
    CHECK(some[0].name == "B");
    CHECK(reason == "SKIPPED: A, C");
    // Issue #246: a sound's "group" is read as written; a file without any
    // (as before) loads as it did, every group "".
    const auto grouped = pun::app::read_factory_sounds(
        R"({"format": 1, "sounds": [{"name": "O", "family": "instruments", "group": "organs", "tracks": [{"a": {"osc": {"wave": "sine"}}}]},
                                     {"name": "P", "family": "pads", "group": 7, "tracks": [{"a": {"osc": {"wave": "saw"}}}]},
                                     {"name": "Q", "family": "instruments", "tracks": [{"a": {"osc": {"wave": "saw"}}}]}]})",
        &reason);
    CHECK(reason.empty());
    REQUIRE(grouped.size() == 3);
    CHECK(grouped[0].family == u::SoundFamily::instruments);
    CHECK(grouped[0].group == "organs");
    CHECK(grouped[1].group.empty()); // not a string: none
    CHECK(grouped[2].group.empty());
    const auto plain = pun::app::read_factory_sounds(
        R"({"format": 1, "sounds": [{"name": "B", "family": "pads", "tracks": [{"a": {"osc": {"wave": "saw"}}}]}]})", &reason);
    CHECK(reason.empty());
    REQUIRE(plain.size() == 1);
    CHECK(plain[0].family == u::SoundFamily::pads);
    CHECK(plain[0].group.empty());
    CHECK(u::parse_sound_family("instruments") == u::SoundFamily::instruments);
    CHECK(u::sound_family_name(u::SoundFamily::instruments) == "INSTRUMENTS");
}

TEST_CASE("factory sounds: a sound sets the instrument and both chains, keeps the channel, modulators in free slots",
          "[ui][sounds]")
{
    const auto& s = with_lfo();
    REQUIRE(s.modulators.size() == 1);
    REQUIRE(s.assignments.size() == 1);
    u::TrackSound base;
    base.track.a.osc.wave = e::OscWave::square;
    base.track.tape.on = true;
    base.channel.level_db = -6.0f;
    base.channel.pan = 0.25f;
    base.channel.mute = true;
    base.channel.fx.slots[2].type = e::EffectType::tremolo;
    base.channel.midi_fx.slots[0].type = e::MidiFxType::arp;
    base.modulators.slots[0] = macro(); // M1 taken
    base.modulators.slots[2] = macro(); // M3 taken
    e::ModAssignment mine;
    mine.modulator = 0;
    mine.target = e::channel_address(5, e::ChannelParam::pan);
    base.modulators.assignments = {mine};

    const auto plan = u::plan_factory_sound(s, 3, base);
    CHECK(plan.sound.track == s.track);
    CHECK_FALSE(plan.sound.track.tape.on);
    CHECK(plan.sound.channel.fx == s.fx);           // the chain replaced: the tremolo goes
    CHECK(plan.sound.channel.midi_fx == s.midi_fx); // the ARP goes
    CHECK(plan.sound.channel.level_db == -6.0f);    // the rest of the channel as it was
    CHECK(plan.sound.channel.pan == 0.25f);
    CHECK(plan.sound.channel.mute);
    // The LFO in M2, the first free slot, listening to track 4; its
    // assignment after the one there, on track 4's cutoff.
    REQUIRE(plan.slots == std::vector<std::size_t>{1});
    CHECK(plan.dropped == 0);
    CHECK(plan.sound.modulators.slots[0] == macro());
    CHECK(plan.sound.modulators.slots[2] == macro());
    CHECK(plan.sound.modulators.slots[1].type == e::ModType::lfo);
    CHECK(plan.sound.modulators.slots[1].values[static_cast<std::size_t>(e::LfoSetting::note_track)] == 3.0f);
    REQUIRE(plan.sound.modulators.assignments.size() == 2);
    CHECK(plan.sound.modulators.assignments[0] == mine);
    const auto& a = plan.sound.modulators.assignments[1];
    CHECK(a.modulator == 1);
    CHECK(a.target.domain == e::ModDomain::sound);
    CHECK(a.target.track == 3);
    CHECK(a.target.param == static_cast<std::uint8_t>(e::SoundParam::cutoff));
    CHECK(a.from == s.assignments[0].from);
    CHECK(a.to == s.assignments[0].to);

    // Every slot taken: it loads without its LFO, and says so.
    u::TrackSound full = base;
    full.modulators.slots.fill(macro());
    const auto none = u::plan_factory_sound(s, 3, full);
    CHECK(none.dropped == 1);
    CHECK(none.slots.empty());
    CHECK(none.sound.modulators == full.modulators);
    CHECK(none.sound.track == s.track); // the sound itself loads
    CHECK(u::modulators_dropped_text(s, 1) == "NO FREE MODULATOR: VELVET HAZE LOADED WITHOUT ITS LFO");
    // The last free slot is the one it takes.
    full.modulators.slots[15] = e::ModulatorSettings{};
    const auto last = u::plan_factory_sound(s, 3, full);
    CHECK(last.dropped == 0);
    CHECK(last.slots == std::vector<std::size_t>{15});
    // No room in the table for its assignment: left out too.
    u::TrackSound crowded = base;
    crowded.modulators.assignments.assign(e::mod_assignment_capacity, mine);
    CHECK(u::plan_factory_sound(s, 3, crowded).dropped == 1);
    // A sound without modulators leaves the bank alone.
    const auto plain = u::plan_factory_sound(named("ICE BELL"), 3, base);
    CHECK(plain.sound.modulators == base.modulators);
    CHECK(plain.slots.empty());
}

TEST_CASE("factory sounds: the picker's tabs, taps, steps round the family and the slots it releases", "[ui][sounds]")
{
    u::SoundPicker picker(&lib());
    CHECK_FALSE(picker.is_open());
    u::TrackSound before;
    before.modulators.slots[0] = macro();
    picker.open(2, before.modulators);
    CHECK(picker.is_open());
    CHECK(picker.track() == 2);
    CHECK(picker.family() == u::SoundFamily::pads);
    CHECK_FALSE(picker.chosen());
    CHECK_FALSE(picker.loaded());

    const auto basses = picker.in_family(u::SoundFamily::basses);
    REQUIRE(basses.size() >= 5);
    picker.show_family(u::SoundFamily::basses);
    CHECK(picker.shown() == basses);
    // ▶ with none chosen: the first; again: the next; round at the end.
    CHECK(picker.step(1) == basses[0]);
    CHECK(picker.loaded());
    CHECK(picker.step(1) == basses[1]);
    CHECK(picker.step(-1) == basses[0]);
    CHECK(picker.step(-1) == basses.back());
    CHECK(picker.step(1) == basses[0]);
    // A tap: chosen, its family shown.
    const auto leads = picker.in_family(u::SoundFamily::leads);
    CHECK(picker.pick(leads[2]) == leads[2]);
    CHECK(picker.family() == u::SoundFamily::leads);
    CHECK(picker.chosen() == leads[2]);
    CHECK_FALSE(picker.pick(lib().size()));
    // Another tab shown: ◀ with none of it chosen is its last.
    picker.show_family(u::SoundFamily::textures);
    const auto textures = picker.shown();
    CHECK(picker.step(-1) == textures.back());

    // The slots its last sound's modulators hold go back to empty, with
    // their assignments; the rest of the bank stays.
    e::SetModulators bank;
    bank.slots[0] = macro();
    bank.slots[4] = e::default_modulator_settings(e::ModType::lfo);
    e::ModAssignment a;
    a.modulator = 4;
    a.target = e::channel_address(2, e::ChannelParam::level);
    e::ModAssignment b;
    b.modulator = 0;
    b.target = e::channel_address(2, e::ChannelParam::pan);
    bank.assignments = {b, a};
    picker.set_slots({4});
    const auto released = picker.release(bank);
    CHECK(released.slots[0] == macro());
    CHECK(released.slots[4].type == e::ModType::none);
    CHECK(released.assignments == std::vector<e::ModAssignment>{b});
    picker.close();
    CHECK_FALSE(picker.is_open());

    // Opened on a track named after a factory sound: its tab, it chosen; its
    // modulators found where it put them are the picker's own.
    const auto& haze = with_lfo();
    const auto plan = u::plan_factory_sound(haze, 2, before);
    picker.open(2, plan.sound.modulators, "VELVET HAZE");
    CHECK(picker.family() == u::SoundFamily::pads);
    REQUIRE(picker.chosen());
    CHECK(lib()[*picker.chosen()].name == "VELVET HAZE");
    CHECK(picker.slots() == plan.slots);
    // ▶ from it is the next pad.
    const auto pads = picker.shown();
    const auto at = std::find(pads.begin(), pads.end(), *picker.chosen());
    REQUIRE(at != pads.end());
    CHECK(picker.step(1) == pads[static_cast<std::size_t>((at - pads.begin() + 1)) % pads.size()]);
    CHECK(u::sound_family_name(u::SoundFamily::bells_keys) == "BELLS & KEYS");
    CHECK(u::parse_sound_family("basses") == u::SoundFamily::basses);
    CHECK_FALSE(u::parse_sound_family("BASSES"));
}

TEST_CASE("factory sounds: the picker's layout keeps big targets inside the block at 1280 and 1920", "[ui][sounds]")
{
    for (const auto& [w, h] : {std::pair{960, 372}, std::pair{1440, 652}, std::pair{960, 212}}) {
        INFO(w << " x " << h);
        const auto l = u::layout_sound_picker(w, h, 8);
        const auto inside = [&](const u::Rect& r) {
            return r.x >= 0 && r.y >= 0 && r.right() <= w && r.bottom() <= h;
        };
        for (const auto& t : l.tabs) {
            CHECK(inside(t));
            CHECK(t.h >= 44);
            CHECK(t.w >= 100);
        }
        for (const auto* r : {&l.prev, &l.next, &l.done}) {
            CHECK(inside(*r));
            CHECK(r->h >= 44);
            CHECK(r->w >= 88);
        }
        CHECK(l.next.x > l.prev.right());
        // Issue #456: no UNDO; the line takes its room up to DONE.
        CHECK(l.line.x > l.next.right());
        CHECK(l.line.right() + u::sound_picker::gap == l.done.x);
        REQUIRE(l.tiles.size() == 8);
        std::size_t shown = 0;
        for (std::size_t i = 0; i < l.tiles.size(); ++i) {
            const auto& t = l.tiles[i];
            if (t.empty()) {
                continue;
            }
            ++shown;
            CHECK(inside(t));
            CHECK(t.h >= 44);
            CHECK(t.bottom() <= l.prev.y);
            CHECK(t.y >= l.tabs[0].bottom());
            for (std::size_t j = 0; j < i; ++j) {
                const auto& o = l.tiles[j];
                CHECK((o.empty() || t.x >= o.right() || o.x >= t.right() || t.y >= o.bottom() || o.y >= t.bottom()));
            }
        }
        if (h >= 300) {
            CHECK(shown == 8); // a family fits whole
        }
    }
    // 7 sounds at 1280: two even rows (4 + 3).
    CHECK(u::layout_sound_picker(960, 372, 7).columns == 4);
}

TEST_CASE("factory sounds: apply and UNDO through the view model restore the track exactly", "[ui][sounds]")
{
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    const std::size_t t = 1;
    // A track with a sound of its own, a chain, a channel and a modulator
    // with its target.
    REQUIRE(model.make_osc(t));
    REQUIRE(model.set_track_fx(t, 1, e::EffectType::bitcrusher));
    REQUIRE(model.set_track_fx_param(t, 1, 0, 5.0f));
    REQUIRE(model.add_midi_fx(t, e::MidiFxType::chord));
    REQUIRE(model.set_track_level(t, -4.5f));
    REQUIRE(model.set_track_pan(t, -0.3f));
    REQUIRE(model.set_modulator(0, macro()));
    e::ModAssignment mine;
    mine.modulator = 0;
    mine.target = e::channel_address(t, e::ChannelParam::pan);
    REQUIRE(model.assign_modulation(mine));
    (void)model.update(16.0);
    const auto before = model.track_sound(t);
    REQUIRE(before.track.a.osc.wave == e::OscWave::sine);

    u::SoundPicker picker(&lib());
    picker.open(t, before.modulators);
    const auto load = [&](std::size_t index) {
        u::TrackSound base = model.track_sound(t);
        base.modulators = picker.release(base.modulators);
        const auto plan = u::plan_factory_sound(lib()[index], t, base);
        REQUIRE(model.apply_track_sound(t, plan.sound));
        picker.set_slots(plan.slots);
        return plan;
    };
    // A pad with an LFO: the sound, its chains, the LFO in M2.
    const auto i = static_cast<std::size_t>(&with_lfo() - lib().data());
    REQUIRE(picker.pick(i));
    const auto p1 = load(i);
    (void)model.update(32.0);
    auto now = model.track_sound(t);
    CHECK(now.track == p1.sound.track);
    CHECK(now.channel.fx == with_lfo().fx);
    CHECK(now.channel.midi_fx == with_lfo().midi_fx);
    CHECK(now.channel.level_db == -4.5f); // the channel stays
    CHECK(now.channel.pan == -0.3f);
    CHECK(now.modulators.slots[0] == before.modulators.slots[0]);
    CHECK(now.modulators.slots[1].type == e::ModType::lfo);
    CHECK(now.modulators.assignments.size() == 2);
    CHECK(model.state().tracks[t].has_sound);
    CHECK(model.state().tracks[t].osc_wave == e::OscWave::saw);

    // ▶ to a bass with GLIDE: the pad's LFO goes (its slot is free again).
    picker.show_family(u::SoundFamily::basses);
    const auto b = picker.step(1);
    REQUIRE(b);
    (void)load(*b);
    (void)model.update(48.0);
    now = model.track_sound(t);
    CHECK(now.track == lib()[*b].track);
    CHECK(now.channel.midi_fx == lib()[*b].midi_fx);
    CHECK(now.modulators.slots[1].type == e::ModType::none);
    CHECK(now.modulators.assignments == before.modulators.assignments);
    CHECK(model.track_midi_fx(t).slots[0].type == e::MidiFxType::glide);

    // The player moves the fader meanwhile: a load leaves it.
    REQUIRE(model.set_track_level(t, -9.0f));
    REQUIRE(picker.step(1));
    (void)load(*picker.chosen());
    CHECK(model.track_sound(t).channel.level_db == -9.0f);
    REQUIRE(model.set_track_level(t, -4.5f));

    // The sound before applied again: exactly as before the picker opened.
    REQUIRE(model.apply_track_sound(t, before));
    picker.close();
    (void)model.update(64.0);
    CHECK(model.track_sound(t) == before);
    CHECK(model.state().tracks[t].osc_wave == e::OscWave::sine);
    CHECK(model.track_midi_fx(t).slots[0].type == e::MidiFxType::chord);
}

TEST_CASE("factory sounds: UNDO on an empty track leaves it empty", "[ui][sounds]")
{
    e::Engine engine;
    engine.prepare(48000.0, 512);
    u::ViewModel model(engine, [&](const e::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    const auto before = model.track_sound(0);
    CHECK(before.track.empty());
    CHECK_FALSE(model.state().tracks[0].has_sound);
    const auto plan = u::plan_factory_sound(named("ICE BELL"), 0, before);
    REQUIRE(model.apply_track_sound(0, plan.sound));
    CHECK(model.state().tracks[0].has_sound);
    REQUIRE(model.apply_track_sound(0, before));
    (void)model.update(16.0);
    CHECK(model.track_sound(0) == before);
    CHECK_FALSE(model.state().tracks[0].has_sound);
}
