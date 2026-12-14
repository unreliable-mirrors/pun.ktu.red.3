// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Assign mode (issue #125, ADR 0064, 0162): a control's value action to its
// modulation target for every block (SHAPE, TRACK FX, MIDI FX, MASTER, the
// modulators' settings), the exclusions, and the mode's state machine
// (latch, tap, drag the range's span, pickup, remove at 0, end, a full bank,
// SEL) against an engine; the range's scale by shape (ADR 0188).

#include "support/offline_render.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/chop_effect.hpp>
#include <pun/engine/comp_effect.hpp>
#include <pun/engine/gate_effect.hpp>
#include <pun/engine/delay_effect.hpp>
#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/master_limiter.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/reverb_network.hpp>
#include <pun/engine/track_compressor.hpp>
#include <pun/ui/assign_mode.hpp>
#include <pun/ui/master_tab.hpp>
#include <pun/ui/midi_fx_row.hpp>
#include <pun/ui/modulators.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/track_fx.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

using Catch::Approx;
using pun::engine::ModAddress;
using pun::engine::ModType;
using pun::ui::AssignMode;
using pun::ui::AssignResult;

namespace {

namespace e = pun::engine;
namespace u = pun::ui;

struct Rig {
    e::Engine engine;
    std::optional<u::ViewModel> model;
    double now = 0.0;
    Rig()
    {
        engine.prepare(48000.0, 512);
        model.emplace(engine, [this](const e::Command& c) { return engine.push_command(c); });
        frame();
    }
    void frame()
    {
        now += 20.0;
        (void)model->update(now);
    }
    // A block, so the engine takes the changes queued for the audio thread.
    void render()
    {
        std::vector<float> l(64);
        std::vector<float> r(64);
        float* out[] = {l.data(), r.data()};
        engine.render(nullptr, 0, out, 2, 64);
        e::Event ev{};
        while (engine.pop_event(ev)) {
        }
    }
    [[nodiscard]] std::optional<ModAddress> target(const std::string& action) const
    {
        return u::mod_target_of(*model, action);
    }
    // The bank's assignment, as the engine has it.
    [[nodiscard]] const e::ModAssignment* bank(std::size_t m, const ModAddress& t, bool sel = false) const
    {
        const auto& b = engine.modulation();
        const auto i = b.find(m, t, sel);
        return i < b.assignment_count() ? &b.assignments()[i] : nullptr;
    }
};

std::string shape(u::ShapeCtl c)
{
    return u::shape_action_name(c);
}

std::string tfx_end(u::EndCtl knob, std::optional<std::size_t> track = std::nullopt)
{
    u::TrackFxAction a;
    a.kind = u::TrackFxAction::Kind::end_knob;
    a.knob = knob;
    a.track = track;
    return u::track_fx_action_name(a);
}

std::string master(u::MasterCtl c)
{
    u::MasterAction a;
    a.kind = u::MasterAction::Kind::ctl;
    a.ctl = c;
    return u::master_action_name(a);
}

std::string mod_ctl(std::size_t m, u::ModCtl c)
{
    return u::mod_action_name({u::ModAction::Kind::ctl, m, c});
}

std::string mod_step(std::size_t m, std::size_t step)
{
    return u::mod_action_name({u::ModAction::Kind::step, m, u::ModCtl::count, step});
}

std::size_t idx(auto e)
{
    return static_cast<std::size_t>(e);
}

// An assignment's range, "FROM..TO" ("-0.250..0.250"); "none".
std::string rs(const e::ModAssignment* a)
{
    if (a == nullptr) {
        return "none";
    }
    char b[48];
    const auto z = [](float v) { return std::abs(v) < 5e-4f ? 0.0f : v; }; // no "-0.000"
    std::snprintf(b, sizeof b, "%.3f..%.3f", static_cast<double>(z(a->from)), static_cast<double>(z(a->to)));
    return b;
}

} // namespace

TEST_CASE("assign mode: SHAPE knobs map to the selected track's sound, pinned; the rest have none", "[ui][assign]")
{
    Rig r;
    using S = u::ShapeCtl;
    using P = e::SoundParam;
    CHECK(r.target(shape(S::cutoff)) == e::sound_address(0, P::cutoff));
    CHECK(r.target(shape(S::reso)) == e::sound_address(0, P::resonance));
    CHECK(r.target(shape(S::filter_env)) == e::sound_address(0, P::filter_env));
    CHECK(r.target(shape(S::attack)) == e::sound_address(0, P::attack));
    CHECK(r.target(shape(S::decay)) == e::sound_address(0, P::decay));
    CHECK(r.target(shape(S::sustain)) == e::sound_address(0, P::sustain));
    CHECK(r.target(shape(S::release)) == e::sound_address(0, P::release));
    CHECK(r.target(shape(S::balance)) == e::sound_address(0, P::balance));
    CHECK(r.target(shape(S::b_offset)) == e::sound_address(0, P::b_offset)); // slot B
    CHECK(r.target(shape(S::b_offset))->slot == e::sound_slot_b);
    CHECK(r.target(shape(S::vari)) == e::sound_address(0, P::vari)); // issue #297
    // Issue #152: the filter envelope's tiles and VEL; its handles in the
    // FILTER view are those tiles.
    CHECK(r.target(shape(S::filter_attack)) == e::sound_address(0, P::filter_attack));
    CHECK(r.target(shape(S::filter_decay)) == e::sound_address(0, P::filter_decay));
    CHECK(r.target(shape(S::filter_sustain)) == e::sound_address(0, P::filter_sustain));
    CHECK(r.target(shape(S::filter_release)) == e::sound_address(0, P::filter_release));
    CHECK(r.target(shape(S::filter_vel)) == e::sound_address(0, P::filter_vel));
    CHECK(r.target(u::shape_handle_action_name(u::Handle::decay, e::SoundSlot::a, u::EnvView::filter)) ==
          e::sound_address(0, P::filter_decay));
    CHECK(r.target(u::shape_handle_action_name(u::Handle::decay, e::SoundSlot::a)) == e::sound_address(0, P::decay));
    // Not engine parameters: time, fine root, X-Fade, the tape, choices, handles.
    for (const auto c : {S::time_value, S::root_fine, S::crossfade, S::tape_length, S::tape_rewind, S::filter_type,
                         S::direction, S::sound, S::envelope}) {
        CHECK_FALSE(r.target(shape(c)));
    }
    CHECK_FALSE(r.target(u::shape_handle_action_name(u::Handle::start, e::SoundSlot::a)));
    CHECK_FALSE(r.target("shape_page"));

    // Another track selected: SHAPE addresses it.
    REQUIRE(r.model->select_track(2));
    r.frame();
    REQUIRE(r.model->state().selected == 2);
    CHECK(r.target(shape(S::cutoff)) == e::sound_address(2, P::cutoff));
}

TEST_CASE("assign mode: TRACK FX tiles map to the parameter they write; the channel end to the comp and channel",
          "[ui][assign]")
{
    Rig r;
    REQUIRE(r.model->set_track_fx(0, 0, e::EffectType::tremolo));
    REQUIRE(r.model->set_track_fx(0, 1, e::EffectType::distortion));
    REQUIRE(r.model->set_track_fx(0, 3, e::EffectType::filter));
    r.frame();
    CHECK(r.target("trackfx_fx2_drive") == e::track_fx_address(0, 1, e::DistortionEffect::drive));
    CHECK(r.target("trackfx_fx2_tone") == e::track_fx_address(0, 1, e::DistortionEffect::tone));
    CHECK(r.target("trackfx_fx2_mix") == e::track_fx_address(0, 1, e::track_fx_mix_param));
    CHECK(r.target("trackfx_fx4_cutoff") == e::track_fx_address(0, 3, e::FilterEffect::cutoff));
    CHECK_FALSE(r.target("trackfx_fx2_type"));   // a choice
    CHECK_FALSE(r.target("trackfx_fx2_on"));     // a switch
    CHECK_FALSE(r.target("trackfx_fx3_drive"));  // an empty slot
    CHECK_FALSE(r.target("trackfx_fx2_cutoff")); // not the slot's type
    // TREMOLO's Rate: synced writes a division and a feel (no target); FREE its Hz.
    CHECK_FALSE(r.target("trackfx_fx1_rate"));
    REQUIRE(r.model->set_track_fx_param(0, 0, e::TremoloEffect::rate_mode, 1.0f));
    r.frame();
    CHECK(r.target("trackfx_fx1_rate") == e::track_fx_address(0, 0, e::TremoloEffect::free_hz));
    CHECK(r.target("trackfx_fx1_depth") == e::track_fx_address(0, 0, e::TremoloEffect::depth));

    // The channel end.
    using E = u::EndCtl;
    CHECK(r.target(tfx_end(E::comp_thresh)) == e::track_comp_address(0, idx(e::CompParam::threshold)));
    CHECK(r.target(tfx_end(E::comp_knee)) == e::track_comp_address(0, idx(e::CompParam::knee)));
    CHECK(r.target(tfx_end(E::level)) == e::channel_address(0, e::ChannelParam::level));
    CHECK(r.target(tfx_end(E::pan)) == e::channel_address(0, e::ChannelParam::pan));
    CHECK_FALSE(r.target("trackfx_mute"));
    CHECK_FALSE(r.target("trackfx_comp_on"));
    CHECK_FALSE(r.target("trackfx_send_a")); // the sends went (issue #221)
    // Pinned to a track: that one, not the selected.
    CHECK(r.target(tfx_end(E::pan, 2)) == e::channel_address(2, e::ChannelParam::pan));
    REQUIRE(r.model->set_track_fx(4, 1, e::EffectType::distortion));
    r.frame();
    CHECK(r.target("trackfx_t05_fx2_drive") == e::track_fx_address(4, 1, e::DistortionEffect::drive));
    CHECK_FALSE(r.target("trackfx_t05_fx1_depth")); // T05's slot 1 is empty
}

TEST_CASE("assign mode: LO-FI's eight tiles and Mix are targets", "[ui][assign]")
{
    Rig r;
    REQUIRE(r.model->set_track_fx(0, 2, e::EffectType::lofi));
    r.frame();
    using L = e::LofiEffect;
    CHECK(r.target("trackfx_fx3_age") == e::track_fx_address(0, 2, L::age));
    CHECK(r.target("trackfx_fx3_wow") == e::track_fx_address(0, 2, L::wow));
    CHECK(r.target("trackfx_fx3_flutter") == e::track_fx_address(0, 2, L::flutter));
    CHECK(r.target("trackfx_fx3_tapedrive") == e::track_fx_address(0, 2, L::drive));
    CHECK(r.target("trackfx_fx3_hiss") == e::track_fx_address(0, 2, L::hiss));
    CHECK(r.target("trackfx_fx3_crackle") == e::track_fx_address(0, 2, L::crackle));
    CHECK(r.target("trackfx_fx3_lowpass") == e::track_fx_address(0, 2, L::low_pass));
    CHECK(r.target("trackfx_fx3_highpass") == e::track_fx_address(0, 2, L::high_pass));
    CHECK(r.target("trackfx_fx3_mix") == e::track_fx_address(0, 2, e::track_fx_mix_param));
    CHECK_FALSE(r.target("trackfx_fx3_drive")); // DISTORTION's
}

TEST_CASE("assign mode: AUTOPAN's Depth, Phase, Mix and FREE Rate are targets; the synced Rate is not", "[ui][assign]")
{
    Rig r;
    REQUIRE(r.model->set_track_fx(0, 1, e::EffectType::autopan));
    r.frame();
    using A = e::AutopanEffect;
    CHECK(r.target("trackfx_fx2_depth") == e::track_fx_address(0, 1, A::depth));
    CHECK(r.target("trackfx_fx2_phase") == e::track_fx_address(0, 1, A::phase));
    CHECK(r.target("trackfx_fx2_mix") == e::track_fx_address(0, 1, e::track_fx_mix_param));
    CHECK_FALSE(r.target("trackfx_fx2_rate")); // synced: division and feel, two choices
    CHECK_FALSE(r.target("trackfx_fx2_shape"));
    REQUIRE(r.model->set_track_fx_param(0, 1, A::rate_mode, 1.0f));
    r.frame();
    CHECK(r.target("trackfx_fx2_rate") == e::track_fx_address(0, 1, A::free_hz));
}

TEST_CASE("assign mode: DELAY's FREE time, Fdbk, HP, LP and REVERB's Size, Decay, Pre, Damp, Width are targets; "
          "the switches are not",
          "[ui][assign]")
{
    Rig r;
    REQUIRE(r.model->set_track_fx(0, 0, e::EffectType::delay));
    REQUIRE(r.model->set_track_fx(0, 2, e::EffectType::reverb));
    r.frame();
    using D = e::DelayEffect;
    using R = e::ReverbEffect;
    CHECK_FALSE(r.target("trackfx_fx1_rate")); // synced: a stepped choice
    CHECK(r.target("trackfx_fx1_feedback") == e::track_fx_address(0, 0, D::feedback));
    CHECK(r.target("trackfx_fx1_hp") == e::track_fx_address(0, 0, D::hp_hz));
    CHECK(r.target("trackfx_fx1_lp") == e::track_fx_address(0, 0, D::lp_hz));
    CHECK(r.target("trackfx_fx1_mix") == e::track_fx_address(0, 0, e::track_fx_mix_param));
    CHECK_FALSE(r.target("trackfx_fx1_ping"));
    CHECK_FALSE(r.target("trackfx_fx1_tail"));
    REQUIRE(r.model->set_track_fx_param(0, 0, D::time_mode, 1.0f));
    r.frame();
    CHECK(r.target("trackfx_fx1_rate") == e::track_fx_address(0, 0, D::free_ms));
    CHECK(r.target("trackfx_fx3_size") == e::track_fx_address(0, 2, R::size));
    CHECK(r.target("trackfx_fx3_decay") == e::track_fx_address(0, 2, R::decay));
    CHECK(r.target("trackfx_fx3_pre") == e::track_fx_address(0, 2, R::pre_delay));
    CHECK(r.target("trackfx_fx3_damp") == e::track_fx_address(0, 2, R::damp));
    CHECK(r.target("trackfx_fx3_width") == e::track_fx_address(0, 2, R::width));
    CHECK_FALSE(r.target("trackfx_fx3_freeze"));
    CHECK_FALSE(r.target("trackfx_fx3_tail"));
    CHECK_FALSE(r.target("trackfx_fx3_feedback")); // DELAY's, not REVERB's
}

TEST_CASE("assign mode: EQ's eight tiles and Mix are targets", "[ui][assign]")
{
    Rig r;
    REQUIRE(r.model->set_track_fx(0, 3, e::EffectType::eq));
    r.frame();
    using Q = e::EqEffect;
    CHECK(r.target("trackfx_fx4_lowcut") == e::track_fx_address(0, 3, Q::low_cut));
    CHECK(r.target("trackfx_fx4_lowgain") == e::track_fx_address(0, 3, Q::low_gain));
    CHECK(r.target("trackfx_fx4_lowfreq") == e::track_fx_address(0, 3, Q::low_freq));
    CHECK(r.target("trackfx_fx4_midgain") == e::track_fx_address(0, 3, Q::mid_gain));
    CHECK(r.target("trackfx_fx4_midfreq") == e::track_fx_address(0, 3, Q::mid_freq));
    CHECK(r.target("trackfx_fx4_midq") == e::track_fx_address(0, 3, Q::mid_q));
    CHECK(r.target("trackfx_fx4_highgain") == e::track_fx_address(0, 3, Q::high_gain));
    CHECK(r.target("trackfx_fx4_highfreq") == e::track_fx_address(0, 3, Q::high_freq));
    CHECK(r.target("trackfx_fx4_mix") == e::track_fx_address(0, 3, e::track_fx_mix_param));
    CHECK_FALSE(r.target("trackfx_fx4_lowpass")); // LO-FI's
}

TEST_CASE("assign mode: COMP's tiles, KEY HPF and Mix are targets; its KEY is not", "[ui][assign]")
{
    // Issue #257 (ADR 0300): KEY is a choice, not modulatable.
    Rig r;
    REQUIRE(r.model->set_track_fx(0, 1, e::EffectType::comp));
    r.frame();
    using C = e::CompEffect;
    CHECK(r.target("trackfx_fx2_thresh") == e::track_fx_address(0, 1, C::thresh));
    CHECK(r.target("trackfx_fx2_ratio") == e::track_fx_address(0, 1, C::ratio));
    CHECK(r.target("trackfx_fx2_attack") == e::track_fx_address(0, 1, C::attack));
    CHECK(r.target("trackfx_fx2_release") == e::track_fx_address(0, 1, C::release));
    CHECK(r.target("trackfx_fx2_makeup") == e::track_fx_address(0, 1, C::makeup));
    CHECK(r.target("trackfx_fx2_knee") == e::track_fx_address(0, 1, C::knee));
    CHECK(r.target("trackfx_fx2_keyhpf") == e::track_fx_address(0, 1, C::key_hpf));
    CHECK(r.target("trackfx_fx2_mix") == e::track_fx_address(0, 1, e::track_fx_mix_param));
    CHECK_FALSE(r.target("trackfx_fx2_key"));
}

TEST_CASE("assign mode: GATE's tiles, KEY HPF and Mix are targets; its KEY is not", "[ui][assign]")
{
    // Issue #336 (ADR 0383).
    Rig r;
    REQUIRE(r.model->set_track_fx(0, 1, e::EffectType::gate));
    r.frame();
    using G = e::GateEffect;
    const std::pair<const char*, std::size_t> tiles[] = {
        {"trackfx_fx2_thresh", G::threshold}, {"trackfx_fx2_attack", G::attack}, {"trackfx_fx2_hold", G::hold},
        {"trackfx_fx2_release", G::release},  {"trackfx_fx2_range", G::range},   {"trackfx_fx2_keyhpf", G::key_hpf},
        {"trackfx_fx2_mix", e::track_fx_mix_param}};
    for (const auto& [name, param] : tiles) {
        INFO(name);
        const auto t = r.target(name);
        REQUIRE(t);
        CHECK(*t == e::track_fx_address(0, 1, param));
        CHECK(r.engine.mod_target_spec(*t) != nullptr); // the engine takes it
    }
    CHECK_FALSE(r.target("trackfx_fx2_key"));
    CHECK_FALSE(r.target("trackfx_fx2_ratio")); // COMP's
}

TEST_CASE("assign mode: CHOP's tiles and Mix are targets, its steps are not; RATE and PATTERN snap to their choices",
          "[ui][assign]")
{
    // Issue #338 (ADR 0387).
    Rig r;
    REQUIRE(r.model->set_track_fx(0, 1, e::EffectType::chop));
    r.frame();
    using C = e::ChopEffect;
    const std::pair<const char*, std::size_t> tiles[] = {
        {"trackfx_fx2_rate", C::rate},   {"trackfx_fx2_pattern", C::pattern}, {"trackfx_fx2_depth", C::depth},
        {"trackfx_fx2_swing", C::swing}, {"trackfx_fx2_smooth", C::smooth},   {"trackfx_fx2_mix", e::track_fx_mix_param}};
    for (const auto& [name, param] : tiles) {
        INFO(name);
        const auto t = r.target(name);
        REQUIRE(t);
        CHECK(*t == e::track_fx_address(0, 1, param));
        CHECK(r.engine.mod_target_spec(*t) != nullptr); // the engine takes it
    }
    CHECK_FALSE(r.target("trackfx_fx2_step_05"));
    CHECK_FALSE(r.target("trackfx_fx2_thresh")); // GATE's
}

TEST_CASE("assign mode: MIDI FX knobs map to their parameter; choices and taps have none", "[ui][assign]")
{
    Rig r;
    REQUIRE(r.model->add_midi_fx(0, e::MidiFxType::arp));
    REQUIRE(r.model->add_midi_fx(0, e::MidiFxType::chord));
    REQUIRE(r.model->add_midi_fx(0, e::MidiFxType::offset));
    REQUIRE(r.model->add_midi_fx(0, e::MidiFxType::glide));
    r.frame();
    CHECK(r.target("midifx_fx4_glide_time") == e::midi_fx_address(0, 3, e::GlideMidiEffect::time));
    CHECK_FALSE(r.target("midifx_fx4_glide_sync")); // a choice
    CHECK_FALSE(r.target("midifx_fx4_glide_hold")); // a switch
    CHECK(r.target("midifx_fx1_gate") == e::midi_fx_address(0, 0, e::ArpMidiEffect::gate));
    CHECK(r.target("midifx_fx1_swing") == e::midi_fx_address(0, 0, e::ArpMidiEffect::swing));
    CHECK(r.target("midifx_fx2_strum") == e::midi_fx_address(0, 1, e::ChorderMidiEffect::strum));
    CHECK(r.target("midifx_fx3_offset") == e::midi_fx_address(0, 2, e::OffsetMidiEffect::offset));
    CHECK(r.target("midifx_fx3_slide") == e::midi_fx_address(0, 2, e::OffsetMidiEffect::slide)); // ADR 0358
    CHECK_FALSE(r.target("midifx_fx3_units")); // a choice
    CHECK_FALSE(r.target("midifx_fx1_mode"));  // a choice
    CHECK_FALSE(r.target("midifx_fx1_latch")); // a switch
    CHECK_FALSE(r.target("midifx_fx4_gate"));  // not that slot's effect's
    CHECK_FALSE(r.target("midifx_bypass"));
    // Each mapped one is a target the engine takes.
    for (const auto* a :
         {"midifx_fx1_gate", "midifx_fx1_swing", "midifx_fx2_strum", "midifx_fx3_offset", "midifx_fx3_slide",
          "midifx_fx4_glide_time"}) {
        INFO(a);
        CHECK(r.engine.mod_target_spec(*r.target(a)) != nullptr);
    }
}

TEST_CASE("assign mode: MASTER knobs map to the master COMP, LIMIT and Level", "[ui][assign]")
{
    Rig r;
    using M = u::MasterCtl;
    CHECK(r.target(master(M::comp_thresh)) == e::master_address(e::master_comp_slot, idx(e::CompParam::threshold)));
    CHECK(r.target(master(M::comp_ratio)) == e::master_address(e::master_comp_slot, idx(e::CompParam::ratio)));
    CHECK(r.target(master(M::comp_makeup)) == e::master_address(e::master_comp_slot, idx(e::CompParam::makeup)));
    CHECK(r.target(master(M::limit_ceiling)) == e::master_address(e::master_limit_slot, idx(e::LimitParam::ceiling)));
    CHECK(r.target(master(M::limit_release)) == e::master_address(e::master_limit_slot, idx(e::LimitParam::release)));
    CHECK(r.target(master(M::level)) == e::master_address(e::master_level_slot, 0));
    for (const auto c : {M::limit_lookahead, M::cue_mix, M::cue_level, M::click_level}) {
        CHECK_FALSE(r.target(master(c)));
    }
    CHECK_FALSE(r.target("master_delay_fdbk")); // the returns went (issue #221)
    CHECK_FALSE(r.target("master_return_a"));
    // Each mapped one is a target the engine takes.
    for (std::size_t c = 0; c < u::master_ctl_count; ++c) {
        if (const auto t = r.target(master(static_cast<M>(c)))) {
            CHECK(r.engine.mod_target_spec(*t) != nullptr);
        }
    }
}

TEST_CASE("assign mode: modulator settings map by type; a modulator's own settings are excluded", "[ui][assign]")
{
    Rig r;
    REQUIRE(r.model->set_modulator(0, e::default_modulator_settings(ModType::lfo))); // synced
    REQUIRE(r.model->set_modulator(1, e::default_modulator_settings(ModType::macro)));
    REQUIRE(r.model->set_modulator(2, e::default_modulator_settings(ModType::step)));
    REQUIRE(r.model->set_modulator(3, e::default_modulator_settings(ModType::env)));
    r.frame();
    using C = u::ModCtl;
    // The synced lengths (issue #301, ADR 0345), STEP's a choice tile; no other choice.
    CHECK(r.target(mod_ctl(0, C::lfo_rate)) == e::modulator_setting_address(0, idx(e::LfoSetting::division)));
    CHECK(r.target(mod_ctl(2, C::step_length)) == e::modulator_setting_address(2, idx(e::StepSetting::length)));
    for (const auto c : {C::step_count, C::step_feel, C::step_retrigger}) {
        CHECK_FALSE(r.target(mod_ctl(2, c)));
    }
    for (const auto c : {C::env_mode, C::env_trigger, C::env_every}) {
        CHECK_FALSE(r.target(mod_ctl(3, c)));
    }
    for (const auto c : {C::lfo_rate_mode, C::lfo_feel, C::lfo_retrigger}) {
        CHECK_FALSE(r.target(mod_ctl(0, c)));
    }
    CHECK(r.target(mod_ctl(0, C::lfo_phase)) == e::modulator_setting_address(0, idx(e::LfoSetting::phase_deg)));
    CHECK_FALSE(r.target(mod_ctl(0, C::lfo_shape)));
    CHECK_FALSE(r.target(mod_ctl(0, C::lfo_track)));
    CHECK(r.target(mod_ctl(1, C::macro_value)) == e::modulator_setting_address(1, idx(e::MacroSetting::value)));
    CHECK(r.target(mod_ctl(1, C::macro_smoothing)) ==
          e::modulator_setting_address(1, idx(e::MacroSetting::smoothing_ms)));
    CHECK_FALSE(r.target(mod_ctl(1, C::lfo_phase))); // not its type
    CHECK(r.target(mod_ctl(3, C::env_attack)) == e::modulator_setting_address(3, idx(e::EnvSetting::attack_ms)));
    CHECK(r.target(mod_step(2, 0)) == e::modulator_setting_address(2, e::step_value_setting(0)));
    CHECK(r.target(mod_step(2, 15)) == e::modulator_setting_address(2, e::step_value_setting(15)));
    CHECK_FALSE(r.target(mod_ctl(5, C::lfo_phase))); // an empty slot
    // FREE: the Rate is its Hz.
    REQUIRE(r.model->set_modulator_setting(0, idx(e::LfoSetting::rate_mode), static_cast<float>(e::LfoRateMode::free)));
    r.frame();
    CHECK(r.target(mod_ctl(0, C::lfo_rate)) == e::modulator_setting_address(0, idx(e::LfoSetting::free_hz)));

    // The GATE's continuous settings, for every type; its ON is none (issue #299).
    for (std::size_t m = 0; m < 4; ++m) {
        CHECK(r.target(mod_ctl(m, C::gate_low)) == e::modulator_setting_address(m, idx(e::GateSetting::low)));
        CHECK(r.target(mod_ctl(m, C::gate_low_to)) == e::modulator_setting_address(m, idx(e::GateSetting::low_to)));
        CHECK(r.target(mod_ctl(m, C::gate_high)) == e::modulator_setting_address(m, idx(e::GateSetting::high)));
        CHECK(r.target(mod_ctl(m, C::gate_high_to)) == e::modulator_setting_address(m, idx(e::GateSetting::high_to)));
        CHECK(r.target(mod_ctl(m, C::gate_smooth)) == e::modulator_setting_address(m, idx(e::GateSetting::smooth_ms)));
        CHECK_FALSE(r.target(mod_ctl(m, C::gate_on)));
    }
    CHECK_FALSE(r.target(mod_ctl(5, C::gate_low))); // an empty slot

    // Exclusion: M1's own settings aren't M1's targets, but are M2's.
    CHECK_FALSE(u::assign_target(*r.model, mod_ctl(0, C::lfo_phase), 0));
    CHECK(u::assign_target(*r.model, mod_ctl(0, C::lfo_phase), 1));
    CHECK(u::assign_excluded(e::modulator_setting_address(4, 0), 4));
    CHECK_FALSE(u::assign_excluded(e::modulator_setting_address(4, 0), 3));
    CHECK_FALSE(u::assign_excluded(e::channel_address(4, e::ChannelParam::level), 4));
    // Not a block's value action.
    CHECK_FALSE(r.target(""));
    CHECK_FALSE(r.target("tracks_select"));
    CHECK_FALSE(r.target("mod_m01_asn"));
    CHECK(u::assign_banner_text(2, ModType::env) == "ASSIGN M03 ENV \xc2\xb7 TAP A CONTROL \xc2\xb7 DRAG FOR RANGE");
}

TEST_CASE("assign mode: latch, tap the default range, drag its span live, pick up, remove at 0, end", "[ui][assign]")
{
    Rig r;
    auto& m = *r.model;
    REQUIRE(m.set_modulator(0, e::default_modulator_settings(ModType::lfo)));
    REQUIRE(m.set_modulator(2, e::default_modulator_settings(ModType::env)));
    r.frame();
    AssignMode mode;
    const auto level = e::channel_address(0, e::ChannelParam::level);
    const auto pan = e::channel_address(0, e::ChannelParam::pan);

    // Latching: not on an empty slot; ASN again ends; another switches.
    CHECK_FALSE(mode.latch(m, 1));
    CHECK_FALSE(mode.active());
    CHECK_FALSE(mode.press(m, level)); // not active
    REQUIRE(mode.latch(m, 0));
    CHECK(mode.active());
    CHECK(mode.modulator() == 0);
    REQUIRE(mode.latch(m, 0));
    CHECK_FALSE(mode.active());
    REQUIRE(mode.latch(m, 2));
    REQUIRE(mode.latch(m, 0));
    CHECK(mode.active());
    CHECK(mode.modulator() == 0);

    // A tap: LFO's default range, -25..+25% (ADR 0188).
    REQUIRE(mode.press(m, level));
    CHECK(mode.release(m) == AssignResult::assigned);
    REQUIRE(r.bank(0, level) != nullptr);
    CHECK(rs(r.bank(0, level)) == "-0.250..0.250");
    const auto found = u::find_assignment(m, 0, level);
    REQUIRE(found);
    CHECK(rs(&*found) == "-0.250..0.250");
    // A tap on it again picks it up: nothing changes.
    REQUIRE(mode.press(m, level));
    CHECK(mode.gesture_range() == e::ModRange{-0.25f, 0.25f});
    CHECK(mode.release(m) == AssignResult::none);
    CHECK(rs(r.bank(0, level)) == "-0.250..0.250");

    // A drag within the slop is still a tap's press.
    REQUIRE(mode.press(m, pan));
    CHECK(mode.drag(m, -(u::assign::slop - 1)) == AssignResult::none);
    CHECK_FALSE(mode.dragging());
    CHECK(r.bank(0, pan) == nullptr);
    // Past it: 1 px per 1% of TO - FROM, up positive, live; symmetric stays
    // symmetric.
    CHECK(mode.drag(m, -30) == AssignResult::assigned);
    CHECK(mode.dragging());
    REQUIRE(r.bank(0, pan) != nullptr);
    CHECK(rs(r.bank(0, pan)) == "-0.150..0.150");
    CHECK(mode.drag(m, -60) == AssignResult::changed);
    CHECK(rs(r.bank(0, pan)) == "-0.300..0.300");
    CHECK(mode.drag(m, 20) == AssignResult::changed); // below the press: inverted
    CHECK(rs(r.bank(0, pan)) == "0.100..-0.100");
    CHECK(mode.drag(m, -500) == AssignResult::changed); // clamped: a span of 200%
    CHECK(rs(r.bank(0, pan)) == "-1.000..1.000");
    CHECK(mode.drag(m, 20) == AssignResult::changed);
    CHECK(mode.release(m) == AssignResult::none); // a drag's release adds nothing
    CHECK(rs(r.bank(0, pan)) == "0.100..-0.100");

    // Pick-up: a press on the assigned control starts from its span (-20%).
    REQUIRE(mode.press(m, pan));
    CHECK(mode.drag(m, -10) == AssignResult::changed);
    CHECK(rs(r.bank(0, pan)) == "0.050..-0.050");
    // To 0: removed; on past 0 it comes back, with the shape it had.
    CHECK(mode.drag(m, -20) == AssignResult::removed);
    CHECK(r.bank(0, pan) == nullptr);
    CHECK(mode.drag(m, -25) == AssignResult::assigned);
    CHECK(rs(r.bank(0, pan)) == "-0.025..0.025");
    CHECK(mode.drag(m, -20) == AssignResult::removed);
    CHECK(mode.release(m) == AssignResult::none);
    CHECK(r.bank(0, pan) == nullptr);
    CHECK(m.modulators().targets[0] == 1);

    // ENV's default: 0..+25%; a drag keeps it one-sided, up to 100%, and
    // inverts it past 0.
    REQUIRE(mode.latch(m, 2));
    REQUIRE(mode.press(m, pan));
    CHECK(mode.release(m) == AssignResult::assigned);
    CHECK(rs(r.bank(2, pan)) == "0.000..0.250");
    REQUIRE(mode.press(m, level));
    CHECK(mode.drag(m, -40) == AssignResult::assigned);
    CHECK(rs(r.bank(2, level)) == "0.000..0.400");
    CHECK(mode.drag(m, -500) == AssignResult::changed);
    CHECK(rs(r.bank(2, level)) == "0.000..1.000");
    CHECK(mode.drag(m, 30) == AssignResult::changed);
    CHECK(rs(r.bank(2, level)) == "0.000..-0.300");
    (void)mode.release(m);
    // A lopsided range scales both ends in proportion, within -1..1.
    e::ModAssignment a = *r.bank(2, pan);
    a.from = -0.1f;
    a.to = 0.4f;
    REQUIRE(m.assign_modulation(a));
    REQUIRE(mode.press(m, pan));
    CHECK(mode.gesture_range() == e::ModRange{-0.1f, 0.4f});
    CHECK(mode.drag(m, -10) == AssignResult::changed);
    CHECK(rs(r.bank(2, pan)) == "-0.120..0.480");
    CHECK(mode.drag(m, -500) == AssignResult::changed); // TO reaches +100% at a span of 125%
    CHECK(rs(r.bank(2, pan)) == "-0.250..1.000");
    (void)mode.release(m);
    // FROM = TO (a constant offset, from the target list): the type's shape.
    a.from = 0.2f;
    a.to = 0.2f;
    REQUIRE(m.assign_modulation(a));
    REQUIRE(mode.press(m, pan));
    CHECK(mode.drag(m, -10) == AssignResult::changed);
    CHECK(rs(r.bank(2, pan)) == "0.000..0.100");
    (void)mode.release(m);

    // Its own settings are refused.
    CHECK_FALSE(mode.press(m, e::modulator_setting_address(2, idx(e::EnvSetting::attack_ms))));
    CHECK(mode.press(m, e::modulator_setting_address(0, idx(e::LfoSetting::phase_deg))));
    mode.cancel();

    // End: DONE / Esc; then presses do nothing.
    mode.end();
    CHECK_FALSE(mode.active());
    CHECK_FALSE(mode.press(m, level));
    // Emptying the modulator ends it.
    REQUIRE(mode.latch(m, 2));
    REQUIRE(m.clear_modulator(2));
    r.frame();
    mode.validate(m);
    CHECK_FALSE(mode.active());
}

TEST_CASE("assign mode: the range's scale keeps its shape", "[ui][assign]")
{
    const e::ModRange none{};
    // Symmetric, one-sided, lopsided, inverted; spans in -2..2.
    CHECK(u::scale_mod_range({-0.25f, 0.25f}, 0.8f, none) == e::ModRange{-0.4f, 0.4f});
    CHECK(u::scale_mod_range({0.0f, 0.25f}, 0.8f, none) == e::ModRange{0.0f, 0.8f});
    CHECK(u::scale_mod_range({0.0f, -0.25f}, -0.5f, none) == e::ModRange{0.0f, -0.5f});
    const auto l = u::scale_mod_range({-0.1f, 0.4f}, 1.0f, none);
    CHECK(l.from == Approx(-0.2f));
    CHECK(l.to == Approx(0.8f));
    CHECK(u::scale_mod_range({-0.25f, 0.25f}, -0.5f, none) == e::ModRange{0.25f, -0.25f}); // inverts
    const auto i = u::scale_mod_range({0.3f, -0.1f}, -0.2f, none); // an inverted one keeps its side
    CHECK(i.from == Approx(0.15f));
    CHECK(i.to == Approx(-0.05f));
    // The span stops where an end reaches 100%.
    CHECK(u::max_span_percent({-0.25f, 0.25f}) == 200);
    CHECK(u::max_span_percent({0.0f, 0.25f}) == 100);
    CHECK(u::max_span_percent({-0.1f, 0.4f}) == 125);
    CHECK(u::max_span_percent({0.2f, 0.2f}) == 0);
    CHECK(u::scale_mod_range({-0.25f, 0.25f}, 5.0f, none) == e::ModRange{-1.0f, 1.0f});
    CHECK(u::scale_mod_range({0.0f, 0.25f}, -3.0f, none) == e::ModRange{0.0f, -1.0f});
    // No span: the fallback's shape (the type's default); none at all: 0 / 0.
    CHECK(u::scale_mod_range({0.2f, 0.2f}, 0.5f, e::default_mod_range(ModType::lfo)) == e::ModRange{-0.25f, 0.25f});
    CHECK(u::scale_mod_range({0.2f, 0.2f}, 0.5f, none) == none);
    // Each type's tap.
    CHECK(e::default_mod_range(ModType::lfo) == e::ModRange{-0.25f, 0.25f});
    CHECK(e::default_mod_range(ModType::random) == e::ModRange{-0.25f, 0.25f});
    CHECK(e::default_mod_range(ModType::step) == e::ModRange{-0.25f, 0.25f});
    CHECK(e::default_mod_range(ModType::env) == e::ModRange{0.0f, 0.25f});
    CHECK(e::default_mod_range(ModType::note) == e::ModRange{0.0f, 0.25f});
    CHECK(e::default_mod_range(ModType::macro) == e::ModRange{0.0f, 0.25f});
}

TEST_CASE("assign mode: a full bank refuses a new target; a SEL assignment is edited as it is", "[ui][assign]")
{
    Rig r;
    auto& m = *r.model;
    for (std::size_t k = 0; k < e::modulator_count; ++k) {
        REQUIRE(m.set_modulator(k, e::default_modulator_settings(ModType::macro)));
    }
    // 256: every modulator on 16 sound targets of tracks 1-2.
    for (std::size_t k = 0; k < e::modulator_count; ++k) {
        for (std::size_t t = 0; t < 2; ++t) {
            for (std::size_t p = 0; p < 8; ++p) {
                e::ModAssignment a;
                a.modulator = static_cast<std::uint8_t>(k);
                a.target = e::sound_address(t, static_cast<e::SoundParam>(p));
                REQUIRE(m.assign_modulation(a));
            }
            r.render();
        }
    }
    r.frame();
    REQUIRE(m.modulators().assignments == e::mod_assignment_capacity);
    AssignMode mode;
    REQUIRE(mode.latch(m, 0));
    const auto level = e::channel_address(0, e::ChannelParam::level);
    REQUIRE(mode.press(m, level));
    CHECK(mode.release(m) == AssignResult::full);
    CHECK(r.bank(0, level) == nullptr);
    // An existing one still changes.
    const auto cutoff = e::sound_address(0, e::SoundParam::cutoff);
    REQUIRE(mode.press(m, cutoff));
    CHECK(mode.drag(m, -10) == AssignResult::changed);
    CHECK(rs(r.bank(0, cutoff)) == "0.000..0.350"); // 0..+25% one-sided
    (void)mode.release(m);
    REQUIRE(m.remove_modulation(0, cutoff, false));

    // SEL: M1 on SEL's Level (stored as T05's); the selected track's Level
    // finds it and a drag edits it, SEL kept.
    e::ModAssignment sel;
    sel.modulator = 0;
    sel.target = e::channel_address(4, e::ChannelParam::level);
    sel.to = 0.5f;
    sel.follow_selected = true;
    REQUIRE(m.assign_modulation(sel));
    r.frame();
    const auto found = u::find_assignment(m, 0, level);
    REQUIRE(found);
    CHECK(found->follow_selected);
    REQUIRE(mode.press(m, level));
    CHECK(mode.drag(m, -10) == AssignResult::changed);
    CHECK(rs(r.bank(0, sel.target, true)) == "0.000..0.600");
    CHECK(r.bank(0, level) == nullptr);
    (void)mode.release(m);
    // Another track's Level doesn't find it.
    CHECK_FALSE(u::find_assignment(m, 0, e::channel_address(1, e::ChannelParam::level)));
}

TEST_CASE("assign mode: a long press on ASN is one-shot; the first target gesture ends it", "[ui][assign]")
{
    Rig r;
    auto& m = *r.model;
    REQUIRE(m.set_modulator(0, e::default_modulator_settings(ModType::lfo)));
    REQUIRE(m.set_modulator(2, e::default_modulator_settings(ModType::env)));
    r.frame();
    AssignMode mode;
    const auto level = e::channel_address(0, e::ChannelParam::level);
    const auto pan = e::channel_address(0, e::ChannelParam::pan);

    CHECK_FALSE(mode.latch_one_shot(m, 1)); // an empty slot
    CHECK_FALSE(mode.active());

    // One-shot: a tap assigns the default range and ends it.
    REQUIRE(mode.latch_one_shot(m, 0));
    CHECK(mode.active());
    CHECK(mode.one_shot());
    CHECK(u::assign_banner_text(0, ModType::lfo, true, false).starts_with("ASSIGN M01 LFO ONCE"));
    CHECK(mode.release(m) == AssignResult::none); // no press: nothing, still on
    CHECK(mode.active());
    REQUIRE(mode.press(m, level));
    CHECK(mode.release(m) == AssignResult::assigned);
    CHECK_FALSE(mode.active());
    CHECK_FALSE(mode.one_shot());
    REQUIRE(r.bank(0, level) != nullptr);
    CHECK(rs(r.bank(0, level)) == "-0.250..0.250");

    // One-shot: a drag sets the range live, the release ends it.
    REQUIRE(mode.latch_one_shot(m, 0));
    REQUIRE(mode.press(m, pan));
    CHECK(mode.drag(m, -30) == AssignResult::assigned);
    CHECK(mode.active()); // still pressed
    CHECK(mode.drag(m, -40) == AssignResult::changed);
    CHECK(mode.release(m) == AssignResult::none);
    CHECK_FALSE(mode.active());
    REQUIRE(r.bank(0, pan) != nullptr);
    CHECK(rs(r.bank(0, pan)) == "-0.200..0.200");

    // One-shot: a pick-up (a tap on an assigned control) ends it too.
    REQUIRE(mode.latch_one_shot(m, 0));
    REQUIRE(mode.press(m, level));
    CHECK(mode.release(m) == AssignResult::none);
    CHECK_FALSE(mode.active());

    // A latched one turned one-shot; a tap of ASN (latch) ends either; the
    // excluded target (its own settings) doesn't count as a gesture.
    REQUIRE(mode.latch(m, 0));
    CHECK_FALSE(mode.one_shot());
    REQUIRE(mode.latch_one_shot(m, 0));
    CHECK(mode.one_shot());
    CHECK_FALSE(mode.press(m, e::modulator_setting_address(0, 0)));
    CHECK(mode.release(m) == AssignResult::none);
    CHECK(mode.active());
    REQUIRE(mode.latch(m, 0));
    CHECK_FALSE(mode.active());
    // Another modulator's ASN tapped switches to it latched (not one-shot).
    REQUIRE(mode.latch_one_shot(m, 0));
    REQUIRE(mode.latch(m, 2));
    CHECK(mode.active());
    CHECK(mode.modulator() == 2);
    CHECK_FALSE(mode.one_shot());
    REQUIRE(mode.press(m, level));
    CHECK(mode.release(m) == AssignResult::assigned);
    CHECK(mode.active()); // latched: stays
}

TEST_CASE("assign mode: a held ASN pad and a turned knob assign with the turn's span; the release ends it",
          "[ui][assign]")
{
    Rig r;
    auto& m = *r.model;
    REQUIRE(m.set_modulator(0, e::default_modulator_settings(ModType::lfo)));
    REQUIRE(m.set_modulator(2, e::default_modulator_settings(ModType::env)));
    r.frame();
    AssignMode mode;
    const auto level = e::channel_address(0, e::ChannelParam::level);
    const auto pan = e::channel_address(0, e::ChannelParam::pan);
    constexpr float step = 1.0f / 127.0f;

    // Not held: a turn does nothing.
    CHECK(mode.turn(m, "knob1", level, 10 * step) == AssignResult::none);
    CHECK_FALSE(mode.pad_down(m, 1, 0.0)); // an empty slot
    CHECK_FALSE(mode.holding());

    // Held: the turn's movement is the span (1 step per 1%, ADR 0188), live;
    // LFO's shape, symmetric.
    REQUIRE(mode.pad_down(m, 0, 1000.0));
    CHECK(mode.active());
    CHECK(mode.holding());
    CHECK(u::assign_banner_text(0, ModType::lfo, false, true) == "ASSIGN M01 LFO \xc2\xb7 TURN A KNOB FOR RANGE");
    CHECK(mode.turn(m, "knob1", level, 0.0f) == AssignResult::none); // a first message: where it is
    CHECK(r.bank(0, level) == nullptr);
    CHECK(mode.turn(m, "knob1", level, 32 * step) == AssignResult::assigned);
    REQUIRE(r.bank(0, level) != nullptr);
    CHECK(rs(r.bank(0, level)) == "-0.160..0.160");
    CHECK(mode.turn(m, "knob1", level, 32 * step) == AssignResult::changed);
    CHECK(rs(r.bank(0, level)) == "-0.320..0.320");
    CHECK(mode.turn(m, "knob1", level, 200 * step) == AssignResult::changed);
    CHECK(rs(r.bank(0, level)) == "-1.000..1.000"); // clamped: a span of 200%
    CHECK(mode.gesture_range() == e::ModRange{-1.0f, 1.0f});
    // Back down: the sum counts past the clamp (relative to where the knob began).
    CHECK(mode.turn(m, "knob1", level, -264 * step) == AssignResult::removed); // back to where it began: 0
    CHECK(r.bank(0, level) == nullptr);
    CHECK(mode.turn(m, "knob1", level, -32 * step) == AssignResult::assigned);
    CHECK(rs(r.bank(0, level)) == "0.160..-0.160");

    // Another knob: its own gesture on its own target, from 0.
    CHECK(mode.turn(m, "knob2", pan, -64 * step) == AssignResult::assigned);
    REQUIRE(r.bank(0, pan) != nullptr);
    CHECK(rs(r.bank(0, pan)) == "0.320..-0.320");
    // The first knob again picks up its span (-32%) and adds to it.
    CHECK(mode.turn(m, "knob1", level, 13 * step) == AssignResult::changed);
    CHECK(rs(r.bank(0, level)) == "0.095..-0.095");
    // Its own settings are refused (the caller moves the control instead).
    CHECK(mode.turn(m, "knob3", e::modulator_setting_address(0, 0), 10 * step) == AssignResult::refused);

    // The release ends it (a knob was turned).
    CHECK_FALSE(mode.pad_up(2, 1100.0)); // another pad: ignored
    CHECK(mode.holding());
    CHECK(mode.pad_up(0, 1100.0));
    CHECK_FALSE(mode.active());
    CHECK_FALSE(mode.holding());
    CHECK(mode.turn(m, "knob1", level, 10 * step) == AssignResult::none);
    CHECK(rs(r.bank(0, level)) == "0.095..-0.095");

    // A short tap latches (0162); the pad again ends it.
    REQUIRE(mode.pad_down(m, 2, 2000.0));
    CHECK_FALSE(mode.pad_up(2, 2100.0));
    CHECK(mode.active());
    CHECK_FALSE(mode.holding());
    CHECK(mode.turn(m, "knob1", level, 10 * step) == AssignResult::none); // latched, not held: knobs move controls
    CHECK_FALSE(mode.pad_down(m, 2, 3000.0));
    CHECK_FALSE(mode.active());
    CHECK_FALSE(mode.pad_up(2, 3050.0));

    // Held a long press without a turn: the release ends it.
    REQUIRE(mode.pad_down(m, 2, 4000.0));
    CHECK(mode.pad_up(2, 4000.0 + u::assign::hold_ms));
    CHECK_FALSE(mode.active());

    // A held pad switches from a latched other modulator; ENV one-sided.
    REQUIRE(mode.latch(m, 0));
    REQUIRE(mode.pad_down(m, 2, 5000.0));
    CHECK(mode.modulator() == 2);
    CHECK(mode.turn(m, "free:1:20", pan, 20 * step) == AssignResult::assigned);
    REQUIRE(r.bank(2, pan) != nullptr);
    CHECK(rs(r.bank(2, pan)) == "0.000..0.200");
    // Esc while held ends it; the release then does nothing.
    mode.end();
    CHECK_FALSE(mode.holding());
    CHECK_FALSE(mode.pad_up(2, 5100.0));
    CHECK_FALSE(mode.active());
}

TEST_CASE("assign mode: an LFO assigned to OFFSET through the app moves the live notes (issue #291)", "[ui][assign]")
{
    // As played: OFFSET added to the track's MIDI FX, an LFO (synced, 1 bar)
    // on M1, assign mode, OFFSET's knob tapped and dragged to the full span,
    // then short key presses. Each note goes out where the LFO has OFFSET.
    Rig r;
    auto& m = *r.model;
    pun::test::publish_a440(r.engine);
    REQUIRE(m.add_midi_fx(0, e::MidiFxType::offset));
    REQUIRE(m.set_modulator(0, e::default_modulator_settings(ModType::lfo)));
    r.frame();
    r.render();
    r.frame();
    AssignMode mode;
    REQUIRE(mode.latch(m, 0));
    const auto target = r.target("midifx_fx1_offset");
    REQUIRE(target);
    REQUIRE(mode.press(m, *target));
    CHECK(mode.drag(m, -500) == AssignResult::assigned);
    (void)mode.release(m);
    REQUIRE(r.bank(0, *target) != nullptr);
    std::vector<int> notes;
    for (int k = 0; k < 8; ++k) { // a key every 0.25 s: 8 across the LFO's cycle (2 s at 120 BPM)
        r.frame();
        REQUIRE(m.play_note(0, 69, 1.0f, true));
        (void)pun::test::render_offline(r.engine, 512, {});
        int note = -1;
        for (std::size_t i = 0; i < r.engine.voices().voice_count(); ++i) {
            const auto v = r.engine.voices().info(i);
            if (v.stage != e::AmpEnvelope::Stage::idle && v.stage != e::AmpEnvelope::Stage::release) {
                note = v.note;
            }
        }
        INFO("key " << k);
        CHECK(note >= 0);
        notes.push_back(note);
        REQUIRE(m.play_note(0, 69, 0.0f, false));
        (void)pun::test::render_offline(r.engine, 11488, {});
    }
    std::sort(notes.begin(), notes.end());
    CHECK(notes.back() - notes.front() >= 24); // up and down, not the base every time (+-24 at the full span)
    CHECK(std::unique(notes.begin(), notes.end()) - notes.begin() >= 3);
}
