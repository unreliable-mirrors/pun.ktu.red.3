// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH's movement defaults by voice kind (issue #418, ADR 0433 decision 8):
// a new sound gets CLASSIC's, a change of voice kind moves the controls the
// player hasn't touched, the double-click defaults follow the kind, and an
// old set keeps what it saved.

#include <pun/engine/engine.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>

using namespace pun::ui;
using pun::engine::SamplerZone;
using pun::engine::SoundSlot;
using pun::engine::SpeechControls;
using pun::engine::SpeechSettings;

namespace {

constexpr const char* neural_voice = "neural/en_US-amy-medium";

// The kind controls of `c` equal `kind`'s.
bool at_kind(const SpeechControls& c, SpeechVoiceKind kind)
{
    const auto k = speech_kind_controls(kind);
    return c.correct_ms == k.correct_ms && c.vibrato == k.vibrato && c.vib_rate == k.vib_rate &&
           c.vib_delay_ms == k.vib_delay_ms && c.drift == k.drift && c.scoop_ms == k.scoop_ms &&
           c.early == k.early && c.bright == k.bright && c.breath == k.breath;
}

struct Model {
    pun::engine::Engine engine;
    ViewModel model{engine, [this](const pun::engine::Command& c) { return engine.push_command(c); }};
    Model()
    {
        engine.prepare(48000.0, 256);
        model.update(0.0);
    }
    bool voice(SoundSlot slot, const std::string& id)
    {
        return model.edit_speech(0, slot, [&](SpeechSettings& s) { s.voice = id; });
    }
    SpeechControls controls(SoundSlot slot) const
    {
        const auto z = engine.track_zone(0);
        return slot == SoundSlot::b ? z->b.speech_controls : z->speech_controls;
    }
};

} // namespace

TEST_CASE("speech kind: the kinds' settings; NEURAL is CLASSIC plus EARLY, BRIGHT, BREATH at half", "[speech][kind]")
{
    CHECK(speech_voice_kind("classic/silver") == SpeechVoiceKind::classic);
    CHECK(speech_voice_kind("classic") == SpeechVoiceKind::classic);
    CHECK(speech_voice_kind("") == SpeechVoiceKind::classic);
    CHECK(speech_voice_kind(neural_voice) == SpeechVoiceKind::neural);

    const auto classic = speech_kind_controls(SpeechVoiceKind::classic);
    CHECK(classic.correct_ms == 40.0);
    CHECK(classic.vibrato == 35.0);
    CHECK(classic.vib_rate == 5.5);
    CHECK(classic.vib_delay_ms == 250.0);
    CHECK(classic.drift == 4.0);
    CHECK(classic.scoop_ms == 50.0);
    CHECK(classic.early == 0.0);
    CHECK(classic.bright == 0.0);
    CHECK(classic.breath == 0.0);
    auto neural = speech_kind_controls(SpeechVoiceKind::neural);
    CHECK(neural.early == 0.5);
    CHECK(neural.bright == 0.5);
    CHECK(neural.breath == 0.5);
    neural.early = neural.bright = neural.breath = 0.0;
    CHECK(neural == classic);
    // The rest are SpeechControls' own: BLEND, BANDS, SHIFT aren't the kind's.
    CHECK(classic.blend == SpeechControls{}.blend);
    CHECK(classic.bands == SpeechControls{}.bands);
    CHECK(classic.shift == SpeechControls{}.shift);
    CHECK(speech_kind_ctl(ShapeCtl::speech_correct));
    CHECK(speech_kind_ctl(ShapeCtl::speech_breath));
    CHECK_FALSE(speech_kind_ctl(ShapeCtl::speech_blend));
    CHECK_FALSE(speech_kind_ctl(ShapeCtl::speech_rate));
    CHECK_FALSE(speech_kind_ctl(ShapeCtl::a_oct));
}

TEST_CASE("speech kind: a new SPEECH sound has CLASSIC's settings, in A and in B", "[speech][kind]")
{
    const auto z = with_speech(with_speech(SamplerZone{}, SoundSlot::a), SoundSlot::b);
    REQUIRE(z.speech != nullptr);
    CHECK(speech_voice_kind(z.speech->settings().voice) == SpeechVoiceKind::classic);
    CHECK(at_kind(z.speech_controls, SpeechVoiceKind::classic));
    CHECK(at_kind(z.b.speech_controls, SpeechVoiceKind::classic));

    Model m;
    REQUIRE(m.model.make_speech(0));
    CHECK(at_kind(m.controls(SoundSlot::a), SpeechVoiceKind::classic));
}

TEST_CASE("speech kind: a change of voice kind moves the untouched controls and keeps the touched ones",
          "[speech][kind]")
{
    Model m;
    REQUIRE(m.model.make_speech(0));
    REQUIRE(m.model.make_speech(0, SoundSlot::b));

    // Untouched: NEURAL's, and back.
    REQUIRE(m.voice(SoundSlot::a, neural_voice));
    CHECK(at_kind(m.controls(SoundSlot::a), SpeechVoiceKind::neural));
    CHECK(at_kind(m.controls(SoundSlot::b), SpeechVoiceKind::classic)); // B's own
    REQUIRE(m.voice(SoundSlot::a, "classic/slate"));
    CHECK(at_kind(m.controls(SoundSlot::a), SpeechVoiceKind::classic));

    // Another voice of the same kind: nothing moves.
    ShapeCtlContext ctx;
    auto z = *m.engine.track_zone(0);
    z = set_shape_value(z, ShapeCtl::speech_vibrato, 60.0f, ctx);
    z = set_shape_value(z, ShapeCtl::speech_bright, 20.0f, ctx);
    z = set_shape_value(z, ShapeCtl::speech_drift, 4.0f, ctx); // set to the default: untouched
    REQUIRE(m.model.publish_zone(0, z));
    REQUIRE(m.voice(SoundSlot::a, "classic/silver"));
    auto c = m.controls(SoundSlot::a);
    CHECK(c.vibrato == 60.0);
    CHECK(c.bright == 0.2);

    // To NEURAL: the touched ones stay, the others move.
    REQUIRE(m.voice(SoundSlot::a, neural_voice));
    c = m.controls(SoundSlot::a);
    CHECK(c.vibrato == 60.0);
    CHECK(c.bright == 0.2);
    CHECK(c.early == 0.5);
    CHECK(c.breath == 0.5);
    CHECK(c.drift == 4.0);
    CHECK(c.correct_ms == 40.0);

    // BREATH touched under NEURAL; back to CLASSIC: it stays, EARLY goes.
    z = set_shape_value(*m.engine.track_zone(0), ShapeCtl::speech_breath, 80.0f, ctx);
    REQUIRE(m.model.publish_zone(0, z));
    REQUIRE(m.voice(SoundSlot::a, "classic/silver"));
    c = m.controls(SoundSlot::a);
    CHECK(c.breath == 0.8);
    CHECK(c.early == 0.0);
    CHECK(c.bright == 0.2);
    CHECK(c.vibrato == 60.0);

    // Not the voice: nothing moves.
    const auto before = m.controls(SoundSlot::a);
    REQUIRE(m.model.edit_speech(0, SoundSlot::a, [](SpeechSettings& s) { s.text = "la la"; }));
    CHECK(m.controls(SoundSlot::a) == before);

    // ROBOT's BLEND, BANDS, SHIFT aren't the kind's: they stay.
    z = set_shape_value(*m.engine.track_zone(0), ShapeCtl::speech_blend, 30.0f, ctx);
    REQUIRE(m.model.publish_zone(0, z));
    REQUIRE(m.voice(SoundSlot::a, neural_voice));
    CHECK(m.controls(SoundSlot::a).blend == 0.3);
}

TEST_CASE("speech kind: each kind control's double-click default is its kind's", "[speech][kind]")
{
    using K = SpeechVoiceKind;
    CHECK(speech_ctl_value_spec(ShapeCtl::speech_correct, K::classic).def == 40.0f);
    CHECK(speech_ctl_value_spec(ShapeCtl::speech_vibrato, K::classic).def == 35.0f);
    CHECK(speech_ctl_value_spec(ShapeCtl::speech_vibrato, K::neural).def == 35.0f);
    CHECK(speech_ctl_value_spec(ShapeCtl::speech_vib_rate, K::classic).def == 5.5f);
    CHECK(speech_ctl_value_spec(ShapeCtl::speech_vib_delay, K::classic).def == 250.0f);
    CHECK(speech_ctl_value_spec(ShapeCtl::speech_drift, K::classic).def == 4.0f);
    CHECK(speech_ctl_value_spec(ShapeCtl::speech_scoop, K::classic).def == 50.0f);
    for (const auto ctl : {ShapeCtl::speech_early, ShapeCtl::speech_bright, ShapeCtl::speech_breath}) {
        CHECK(speech_ctl_value_spec(ctl, K::classic).def == 0.0f);
        CHECK(speech_ctl_value_spec(ctl, K::neural).def == 50.0f);
    }
    // The range is the control's own; BLEND's default isn't the kind's.
    const auto spec = speech_ctl_value_spec(ShapeCtl::speech_vibrato, K::neural);
    CHECK(spec.min == shape_ctl_value_spec(ShapeCtl::speech_vibrato).min);
    CHECK(spec.max == shape_ctl_value_spec(ShapeCtl::speech_vibrato).max);
    CHECK(speech_ctl_value_spec(ShapeCtl::speech_blend, K::neural).def ==
          shape_ctl_value_spec(ShapeCtl::speech_blend).def);
}

TEST_CASE("speech kind: an old set keeps what it saved; a change of kind after loading follows the rule",
          "[speech][kind][set]")
{
    // A set saved before the kinds: no movement, CORRECT 120 ms.
    pun::engine::SetState s;
    s.tracks.resize(1);
    s.tracks[0].a.speech.on = true;
    s.tracks[0].a.speech.voice = "classic/silver";
    s.tracks[0].a.speech.text = "old song";
    SpeechControls saved;
    saved.correct_ms = 120.0;
    saved.vibrato = 0.0;
    saved.drift = 0.0;
    saved.scoop_ms = 0.0;
    s.tracks[0].a.speech_controls = saved;
    pun::engine::clamp_set_state(s);
    const auto read = pun::platform::SetFile::from_json(pun::platform::SetFile::to_json(s));
    REQUIRE(read.state);

    Model m;
    REQUIRE(m.engine.restore_set(*read.state));
    m.model.update(0.0);
    CHECK(m.controls(SoundSlot::a) == saved);

    // Then a NEURAL voice: what is at CLASSIC's (EARLY, BRIGHT, BREATH 0; VIB
    // RATE, VIB DELAY) moves; what isn't (CORRECT, VIBRATO, DRIFT, SCOOP) stays.
    REQUIRE(m.voice(SoundSlot::a, neural_voice));
    const auto c = m.controls(SoundSlot::a);
    CHECK(c.correct_ms == 120.0);
    CHECK(c.vibrato == 0.0);
    CHECK(c.drift == 0.0);
    CHECK(c.scoop_ms == 0.0);
    CHECK(c.early == 0.5);
    CHECK(c.bright == 0.5);
    CHECK(c.breath == 0.5);
}
