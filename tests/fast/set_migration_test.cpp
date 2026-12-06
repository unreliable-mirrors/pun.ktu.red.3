// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SETS (issue #200, ADR 0223): format migrations, tested against stored
// sets. For each change to set.json so far, tests/data/sets holds a small
// set as a set from before it was written ("<adr>-...-before.json") and the
// same set as it is written now ("-now.json", the migrated values spelled
// out), each with the tiny tone.wav as its sample. The old one opens with
// the migrated values, the same state as the new one, and renders bit for
// bit as it does (and not silence). Platform test.

#include "support/stored_sets.hpp"
#include "support/temp_path.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/delay_effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/platform/recovery_file.hpp>
#include <pun/platform/set_file.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using pun::engine::SetState;
using pun::platform::SetFile;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("set-migration");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

// A stored set, packed with its sample and opened as a set file is.
SetState open_stored(const std::string& name, const char* extension = ".punk3")
{
    TempDir t;
    const fs::path path = t.dir / (name + extension);
    pun::test::pack_set(path, pun::test::stored_set_json(name));
    const auto r = SetFile::read(path);
    INFO(name << ": " << r.reason);
    REQUIRE(r.state.has_value());
    return *r.state;
}

pun::engine::EngineConfig manual_config()
{
    pun::engine::EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// Every track plays an A (69) for 150 blocks of 64,
// then lets go; 300 blocks, both channels.
std::vector<float> render_set(const SetState& s)
{
    using pun::engine::Command;
    pun::engine::Engine engine(manual_config());
    engine.prepare(48000.0, 64);
    REQUIRE(engine.restore_set(s));
    while (engine.render_shape_next() || engine.analyze_key_next()) {
    }
    std::vector<float> out, l(64), r(64);
    float* outputs[] = {l.data(), r.data()};
    for (std::size_t t = 0; t < s.tracks.size(); ++t) {
        REQUIRE(engine.push_command(Command::make_note_on(69, 1.0f, 0, static_cast<std::uint8_t>(t))));
    }
    for (int i = 0; i < 300; ++i) {
        if (i == 150) {
            for (std::size_t t = 0; t < s.tracks.size(); ++t) {
                REQUIRE(engine.push_command(Command::make_note_off(69, 0, static_cast<std::uint8_t>(t))));
            }
        }
        engine.render(outputs, 2, 64);
        out.insert(out.end(), l.begin(), l.end());
        out.insert(out.end(), r.begin(), r.end());
    }
    return out;
}

float peak_of(const std::vector<float>& v)
{
    float peak = 0.0f;
    for (const float x : v) {
        peak = std::max(peak, std::abs(x));
    }
    return peak;
}

// The old set and the new one: the same state, the same render, not silent.
SetState check_migrates(const std::string& adr)
{
    const SetState before = open_stored(adr + "-before");
    const SetState now = open_stored(adr + "-now");
    CHECK(before == now);
    const auto a = render_set(before);
    const auto b = render_set(now);
    REQUIRE(a.size() == b.size());
    CHECK(a == b);
    CHECK(peak_of(a) > 0.01f);
    return before;
}

} // namespace

TEST_CASE("a stored set with THEN GO TO and repeat opens with them ignored (ADR 0170)", "[sets][file][migration]")
{
    const SetState s = check_migrates("0170-then-go-to");
    REQUIRE(s.scenes.size() == 2);
    CHECK(s.scenes[0].contents.beats == 8);
    CHECK(s.scenes[0].contents.quantize == pun::engine::LaunchQuantize::beat);
    CHECK(s.scenes[0].contents.slots.at(0) == 1);
    CHECK(s.chain.steps.empty());
    REQUIRE(s.clips.size() == 1);
    CHECK(s.clips[0].contents.notes.size() == 2);
    CHECK(s.transport.tempo_bpm == 128.0);
}

TEST_CASE("a stored set with clip and scene lengths in bars opens with them in beats, 4 a bar (ADR 0323)",
          "[sets][file][migration][meter]")
{
    const SetState s = check_migrates("0323-bars");
    REQUIRE(s.clips.size() == 2);
    CHECK(s.clips[0].contents.beats == 4);
    CHECK(s.clips[1].contents.beats == 8);
    CHECK(s.clips[1].contents.notes.size() == 2); // the note in its second bar is kept
    REQUIRE(s.scenes.size() == 2);
    CHECK(s.scenes[0].contents.beats == 12);
    CHECK(s.scenes[1].contents.is_auto());
    REQUIRE(s.chain.steps.size() == 2);
    CHECK(s.chain.steps[0].length == 2); // chain steps stay in bars

    // Written again: format 2, "beats", no "bars".
    const std::string json = SetFile::to_json(s);
    CHECK(json.find("\"format\": 2") != std::string::npos);
    CHECK(json.find("\"beats\": 8") != std::string::npos);
    CHECK(json.find("\"beats\": 12") != std::string::npos);

    // The stored full set (format 1) too: its clips at 4 beats a bar.
    const SetState full = open_stored("full");
    REQUIRE(full.clips.size() >= 2);
    for (const auto& c : full.clips) {
        CAPTURE(c.contents.name);
        CHECK(c.contents.beats % 4 == 0);
    }
    CHECK(full.clips.front().contents.beats == 4);  // CLIP_001: "bars": 1
    CHECK(full.clips.back().contents.beats == 16);  // LONG: "bars": 4
    REQUIRE(full.scenes.size() == 2);
    CHECK(full.scenes[0].contents.is_auto());
    CHECK(full.scenes[1].contents.beats == 32); // DROP: "bars": 8
}

TEST_CASE("a stored set without a filter envelope opens with the amp ADSR in it and VEL 0 (ADR 0174)", "[sets][file][migration]")
{
    const SetState s = check_migrates("0174-no-filter-env");
    REQUIRE(s.tracks.size() == 1);
    CHECK(s.tracks[0].filter.envelope == s.tracks[0].amp);
    CHECK(s.tracks[0].filter.envelope.decay_seconds == 0.05);
    CHECK(s.tracks[0].filter.env_velocity == 0.0f);
    CHECK(s.tracks[0].filter.env_octaves == 3.0);
}

TEST_CASE("a stored set with depths and polarities opens with FROM and TO (ADR 0188)", "[sets][file][migration]")
{
    const SetState s = check_migrates("0188-depth-polarity");
    const auto& list = s.modulators.assignments;
    REQUIRE(list.size() == 4); // the 0 / 0 one dropped
    CHECK(list[0].from == -0.5f); // BI 0.5
    CHECK(list[0].to == 0.5f);
    CHECK(list[1].from == 0.0f); // UNI 0.25
    CHECK(list[1].to == 0.25f);
    CHECK(list[2].from == 0.0f); // UNI -0.4
    CHECK(list[2].to == -0.4f);
    CHECK(list[3].from == 0.0f); // no polarity: UNI
    CHECK(list[3].to == 0.3f);
}

TEST_CASE("a stored set saved as .punset opens and is offered as a recovery file (ADR 0189)", "[sets][file][migration]")
{
    const SetState punset = open_stored("full", ".punset");
    const SetState punk3 = open_stored("full", ".punk3");
    CHECK(punset == punk3);
    CHECK(punset.tracks.size() == 3);
    CHECK(punset.transport.tempo_bpm == 126.5);

    TempDir t;
    const fs::path folder = pun::platform::RecoveryFiles::folder(t.dir);
    fs::create_directories(folder);
    const fs::path old = pun::platform::RecoveryFiles::old_set_file(folder);
    pun::test::pack_set(old, pun::test::stored_set_json("full"));
    CHECK(pun::platform::RecoveryFiles::exists(folder));
    CHECK(pun::platform::RecoveryFiles::found_set_file(folder) == old);
    const auto r = SetFile::read(pun::platform::RecoveryFiles::found_set_file(folder));
    REQUIRE(r.state.has_value());
    CHECK(*r.state == punk3);
    const auto a = render_set(punset);
    CHECK(a == render_set(punk3));
    CHECK(peak_of(a) > 0.01f);
}

TEST_CASE("a stored set from before oscillators opens with sample sounds (ADR 0191)", "[sets][file][migration]")
{
    const SetState s = check_migrates("0191-no-osc");
    REQUIRE(s.tracks.size() == 1);
    CHECK_FALSE(s.tracks[0].a.osc.on());
    CHECK_FALSE(s.tracks[0].b.osc.on());
    REQUIRE(s.tracks[0].a.audio != nullptr);
    CHECK(s.tracks[0].a.audio == s.tracks[0].b.audio); // one sample, shared
    CHECK(s.tracks[0].a.audio->frames() == 4800);
    CHECK(s.tracks[0].b.root_key == 57);
}

TEST_CASE("a stored set from before FM opens with AMOUNT 0 (ADR 0192)", "[sets][file][migration]")
{
    const SetState s = check_migrates("0192-no-fm");
    REQUIRE(s.tracks.size() == 1);
    CHECK(s.tracks[0].fm.amount == 0.0);
    CHECK(s.tracks[0].a.osc.wave == pun::engine::OscWave::sine);
    CHECK(s.tracks[0].a.audio == nullptr);
}

TEST_CASE("a stored set without an amp Release opens with 30 ms (ADR 0195)", "[sets][file][migration]")
{
    const SetState s = check_migrates("0195-no-release");
    REQUIRE(s.tracks.size() == 2);
    CHECK(s.tracks[0].amp.release_seconds == 0.030);
    CHECK(s.tracks[0].amp.sustain_level == 0.8f);
    CHECK(s.tracks[1].amp.release_seconds == 0.030); // no amp at all
    CHECK(s.tracks[1].filter.envelope.release_seconds == 0.030);
}

TEST_CASE("a stored set from before slicing opens in KEYS with no markers (ADR 0214)", "[sets][file][migration]")
{
    const SetState s = check_migrates("0214-no-slices");
    REQUIRE(s.tracks.size() == 1);
    CHECK(s.tracks[0].a.slices.play == pun::engine::PlayMode::keys);
    CHECK(s.tracks[0].a.slices.count == 0);
    CHECK_FALSE(s.tracks[0].a.slices.one_shot);
}

TEST_CASE("a stored set without KEEP PITCH opens tape-style (ADR 0216)", "[sets][file][migration]")
{
    const SetState s = check_migrates("0216-no-keep-pitch");
    REQUIRE(s.tracks.size() == 1);
    CHECK(s.tracks[0].a.shaped);
    CHECK_FALSE(s.tracks[0].a.shape.keep_pitch);
    CHECK(s.tracks[0].a.shape.speed == 1.5);
}

TEST_CASE("a stored set without warp markers opens with none (ADR 0218)", "[sets][file][migration]")
{
    const SetState s = check_migrates("0218-no-warp");
    REQUIRE(s.tracks.size() == 1);
    CHECK(s.tracks[0].a.shape.warp.count == 0);
}

TEST_CASE("a stored 3.0.1 set with sends opens with DELAYs and REVERBs in slots (ADR 0245)", "[sets][file][migration]")
{
    // Issue #222; the slots' settings and Mix in legacy_sends_test.cpp.
    const SetState s = check_migrates("0245-sends");
    REQUIRE(s.channels.size() == 4);
    CHECK(s.channels[0].fx.slots[0].type == pun::engine::EffectType::delay);
    CHECK(s.channels[0].fx.slots[1].type == pun::engine::EffectType::reverb);
    CHECK(s.channels[1].fx.slots[3].type == pun::engine::EffectType::delay);
    CHECK(s.channels[2].fx.slots[4].type == pun::engine::EffectType::reverb);
}

TEST_CASE("the stored full set opens with every section", "[sets][file][migration]")
{
    const SetState s = open_stored("full");
    {
        // Issue #221: its sends and returns (3.0.1's) are kept aside for #222.
        TempDir t;
        const fs::path path = t.dir / "full.punk3";
        pun::test::pack_set(path, pun::test::stored_set_json("full"));
        const auto r = SetFile::read(path);
        REQUIRE(r.state.has_value());
        CHECK(r.legacy.present);
        CHECK(r.legacy.any_send());
        REQUIRE(r.legacy.sends.size() == 2);
        CHECK(r.legacy.sends[0][0].amount_db == -6.0f);
        CHECK(r.legacy.sends[0][1].pre);
        CHECK(r.legacy.returns.level_db[0] == -3.0f);
        CHECK(r.legacy.returns.delay[3] == 250.0f); // free_ms
        CHECK_FALSE(r.legacy.returns.reverb_on);
    }
    REQUIRE(s.tracks.size() == 3);
    CHECK(s.tracks[2].a.keymap.size() == 2); // issue #196
    CHECK(s.tracks[0].a.audio != nullptr);
    CHECK(s.tracks[0].a.slices.play == pun::engine::PlayMode::slices);
    CHECK(s.tracks[0].a.shape.warp.count == 2);
    CHECK(s.tracks[1].a.osc.wave == pun::engine::OscWave::saw);
    CHECK(s.tracks[1].fm.amount == 2.5);
    REQUIRE(s.channels.size() == 2);
    CHECK(s.channels[0].fx.slots[0].type == pun::engine::EffectType::bitcrusher);
    CHECK(s.channels[0].fx.slots[2].type == pun::engine::EffectType::lofi);
    // Issue #222: its send A (-6 dB into return A at -3 dB, the DELAY ON and
    // wet only) moved into the slot after the LO-FI; B was at -inf.
    CHECK(s.channels[0].fx.slots[3].type == pun::engine::EffectType::delay);
    CHECK(s.channels[0].fx.slots[3].params[pun::engine::DelayEffect::rate] == 9.0f); // 1/16 straight
    CHECK(s.channels[0].fx.slots[4] == pun::engine::SetFxSlot{});
    CHECK(s.channels[0].midi_fx.slots[0].type == pun::engine::MidiFxType::chord);
    CHECK(s.clips.size() == 2);
    CHECK(s.scenes.size() == 2);
    CHECK(s.chain.steps.size() == 2);
    CHECK(s.chain.loop);
    CHECK(s.modulators.assignments.size() == 4); // its "returns/a/feedback" dropped (issue #221)
    CHECK(s.row.present);
    CHECK(s.row.tracks.size() == 2);
    // Saved and opened again, it is the same set.
    TempDir t;
    REQUIRE(SetFile::write(t.dir / "again.punk3", s).ok);
    const auto again = SetFile::read(t.dir / "again.punk3");
    REQUIRE(again.state.has_value());
    CHECK(*again.state == s);
}
