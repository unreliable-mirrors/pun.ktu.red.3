// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The speech library and the engine together (issue #350, ADR 0374): a set
// with a SPEECH sound and a clip's TEXT, its missing speech rendered for real,
// exported: each note sounds, held notes too.

#include "support/signal_analysis.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/export_render.hpp>
#include <pun/speech/render_set.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <vector>

using namespace pun::engine;

namespace {

struct Sink final : ExportSink {
    std::vector<float> left;
    bool write(const ExportBlock& block) override
    {
        left.insert(left.end(), block.master.left, block.master.left + block.frames);
        return true;
    }
};

SetState singing_set()
{
    SetState s;
    s.transport.tempo_bpm = 120.0;
    s.tracks.resize(1);
    s.tracks[0].a.speech = pun::test::speech_settings("one two three");
    ClipContents c;
    c.beats = 4;
    c.text = "unreliable mirrors";
    for (int i = 0; i < 4; ++i) {
        ClipNote n;
        n.pitch = 60;
        n.start = static_cast<ClipTick>(960 * i);
        n.length = 900;
        n.velocity = 127;
        c.notes.push_back(n);
    }
    s.clips.push_back({1, c, false});
    SceneContents scene;
    scene.slots = {1};
    scene.beats = 4;
    s.scenes.push_back({1, scene});
    clamp_set_state(s);
    return s;
}

} // namespace

TEST_CASE("speech render: a set's missing speech, rendered by the library, sings in the export", "[speech]")
{
    SetState s = singing_set();
    REQUIRE(missing_speech(s).size() == 2);
    CHECK(pun::speech::render_missing(s).empty());
    CHECK(missing_speech(s).empty());
    REQUIRE(s.tracks[0].a.speech_renders.size() == 2);
    for (const SpeechRender& r : s.tracks[0].a.speech_renders) {
        CHECK(r.speech->syllables().size() >= 3);
        for (std::size_t i = 0; i < r.speech->syllables().size(); ++i) {
            CAPTURE(r.text, i);
            CHECK(r.speech->hold(i).on());
        }
    }

    ExportSettings settings;
    settings.range = ExportRange::scene_bars(1);
    Sink sink;
    ExportRender exporter(s, settings);
    REQUIRE(exporter.run(sink).status == ExportStatus::done);
    REQUIRE(sink.left.size() >= 96000);
    for (std::size_t i = 0; i < 4; ++i) {
        CAPTURE(i);
        const auto held = std::span<const float>(sink.left).subspan(i * 24000 + 12000, 9600);
        CHECK(pun::test::rms(held) > 0.01); // its vowel goes on, long after the syllable's own length
    }
}

TEST_CASE("speech render: an engine's missing speech; what fails is reported, and stays missing", "[speech]")
{
    EngineConfig config;
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    Engine engine(config);
    engine.prepare(48000.0, 256);
    REQUIRE(engine.restore_set(singing_set()));
    CHECK(engine.missing_speech().size() == 2);
    CHECK(pun::speech::render_missing(engine).empty());
    CHECK(engine.missing_speech().empty());

    SetState s = singing_set();
    s.tracks[0].a.speech.language = "no-such-language";
    s.tracks[0].a.speech_renders.clear();
    const auto failed = pun::speech::render_missing(s);
    REQUIRE(failed.size() == 2);
    CHECK_FALSE(failed[0].error.empty());
    CHECK(missing_speech(s).size() == 2);
    CHECK_FALSE(pun::speech::render({"NEURAL", "en-us", 175, "hello"}).ok());

    // Nothing to say still counts as rendered.
    const auto dots = pun::speech::render({"classic", "en-us", 175, "..."});
    if (dots.ok()) {
        CHECK(dots.speech->syllables().empty());
    }
}
