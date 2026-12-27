// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// punk-render's plain part (issue #469, ADR 0492): the command line, the
// range for a set, the output's name, the SPEECH warnings, the progress text;
// --bpm (issue #470): the tempo read, shown and applied to the set; --info
// (issue #473): its options and the JSON for a set.

#include "support/test_samples.hpp"

#include <pun/cli/render_args.hpp>
#include <pun/cli/set_info.hpp>

#include <pun/engine/speech_sound.hpp>

#include <juce_core/juce_core.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>
#include <vector>

using namespace pun;
using cli::RangeKind;
using ui::ExportFormatChoice;
using ui::ExportRangeChoice;
using ui::ExportRateChoice;
using ui::ExportTailChoice;

namespace {

cli::ParseResult parse(std::vector<std::string> a)
{
    return cli::parse_render_args(a);
}

engine::SetState set_with(std::size_t scenes, std::size_t steps)
{
    engine::SetState s;
    for (std::size_t i = 0; i < scenes; ++i) {
        engine::SetScene scene;
        scene.id = static_cast<engine::SceneId>(10 + i);
        s.scenes.push_back(scene);
    }
    for (std::size_t i = 0; i < steps; ++i) {
        engine::SetChainStep step;
        step.scene = s.scenes.empty() ? engine::no_scene : s.scenes.front().id;
        s.chain.steps.push_back(step);
    }
    return s;
}

} // namespace

TEST_CASE("punk-render: the defaults are EXPORT's", "[punk-render]")
{
    const auto r = parse({"song.punk3"});
    REQUIRE(r.ok());
    CHECK(r.args.sets == std::vector<std::string>{"song.punk3"});
    CHECK(r.args.choices == ui::ExportChoices{}); // WAV 24, SET, no tail, no stems, no normalize
    CHECK(r.args.range.kind == RangeKind::unset);
    CHECK(r.args.bars == 0);
    CHECK(r.args.out.empty());
    CHECK(r.args.out_dir.empty());
    CHECK_FALSE(r.args.overwrite);
    CHECK_FALSE(r.args.quiet);
}

TEST_CASE("punk-render: every option is read", "[punk-render]")
{
    const auto r = parse({"--format", "FLAC16", "--rate=96000", "--tail", "silence", "--stems", "--normalize",
                          "--overwrite", "-q", "--range", "scene:2", "--bars=8", "--out-dir", "renders", "set.punk3"});
    REQUIRE(r.ok());
    CHECK(r.args.choices.format == ExportFormatChoice::flac16);
    CHECK(r.args.choices.rate == ExportRateChoice::r96000);
    CHECK(r.args.choices.tail == ExportTailChoice::until_silence);
    CHECK(r.args.choices.stems);
    CHECK(r.args.choices.normalize);
    CHECK(r.args.overwrite);
    CHECK(r.args.quiet);
    CHECK(r.args.range == cli::RangeArg{RangeKind::scene, 2});
    CHECK(r.args.bars == 8);
    CHECK(r.args.out_dir == "renders");

    const auto o = parse({"-o", "mix.wav", "--quiet", "--", "-odd name.punk3"});
    REQUIRE(o.ok());
    CHECK(o.args.out == "mix.wav");
    CHECK(o.args.quiet);
    CHECK(o.args.sets == std::vector<std::string>{"-odd name.punk3"});

    const std::vector<std::pair<std::string, ExportFormatChoice>> formats{
        {"wav16", ExportFormatChoice::wav16},     {"wav24", ExportFormatChoice::wav24},
        {"wav32f", ExportFormatChoice::wav32f},   {"flac16", ExportFormatChoice::flac16},
        {"flac24", ExportFormatChoice::flac24},   {"mp3", ExportFormatChoice::mp3_320},
        {"opus128", ExportFormatChoice::opus128}, {"opus192", ExportFormatChoice::opus192},
        {"opus256", ExportFormatChoice::opus256}};
    for (const auto& [name, choice] : formats) {
        const auto f = parse({"--format", name, "s.punk3"});
        REQUIRE(f.ok());
        CHECK(f.args.choices.format == choice);
        CHECK(cli::format_name(choice) == name);
    }
    CHECK(parse({"--tail", "2", "s.punk3"}).args.choices.tail == ExportTailChoice::s2);
    CHECK(parse({"--tail", "4", "s.punk3"}).args.choices.tail == ExportTailChoice::s4);
    CHECK(parse({"--rate", "44100", "s.punk3"}).args.choices.rate == ExportRateChoice::r44100);
    CHECK(parse({"--rate", "set", "s.punk3"}).args.choices.rate == ExportRateChoice::set);
    CHECK(parse({"--range", "from:3", "s.punk3"}).args.range == cli::RangeArg{RangeKind::from, 3});
    CHECK(parse({"--range", "step:1", "s.punk3"}).args.range == cli::RangeArg{RangeKind::step, 1});
    CHECK(parse({"--range", "song", "s.punk3"}).args.range == cli::RangeArg{RangeKind::song, 0});
    // The last of an option given twice wins.
    CHECK(parse({"--format", "mp3", "--format", "wav16", "s.punk3"}).args.choices.format == ExportFormatChoice::wav16);
}

TEST_CASE("punk-render: --help and --version need no set", "[punk-render]")
{
    CHECK(parse({"--help"}).ok());
    CHECK(parse({"-h"}).args.help);
    CHECK(parse({"--version"}).args.version);
    CHECK(cli::version_text("3.0.3") == "punk-render 3.0.3");
    const std::string usage = cli::usage_text();
    for (const char* o : {"--out", "--out-dir", "--range", "--bars", "--format", "--rate", "--tail", "--stems",
                          "--normalize", "--overwrite", "--quiet", "--help", "--version"}) {
        CHECK(usage.find(o) != std::string::npos);
    }
}

TEST_CASE("punk-render: bad command lines are refused", "[punk-render]")
{
    CHECK(parse({}).error == "no set given");
    CHECK(parse({"-o", "x.wav", "a.punk3", "b.punk3"}).error ==
          "-o names one file: with several sets (2 given) use --out-dir"); // issue #472
    CHECK_FALSE(parse({"a.punk3", "--bpm", "5", "b.punk3"}).ok()); // a bad value: before any set renders
    CHECK_FALSE(parse({"--format", "ogg", "a.punk3"}).ok());
    CHECK_FALSE(parse({"--rate", "22050", "a.punk3"}).ok());
    CHECK_FALSE(parse({"--tail", "8", "a.punk3"}).ok());
    CHECK_FALSE(parse({"--range", "scene:0", "a.punk3"}).ok());
    CHECK_FALSE(parse({"--range", "step:x", "a.punk3"}).ok());
    CHECK_FALSE(parse({"--range", "bar:2", "a.punk3"}).ok());
    CHECK_FALSE(parse({"--bars", "0", "a.punk3"}).ok());
    CHECK_FALSE(parse({"--bars", "257", "a.punk3"}).ok());
    CHECK(parse({"a.punk3", "--format"}).error == "--format needs a value");
    CHECK(parse({"--stems=1", "a.punk3"}).error == "--stems takes no value");
    CHECK_FALSE(parse({"-o", "x.wav", "--out-dir", "d", "a.punk3"}).ok());
    CHECK_FALSE(parse({"--range", "song", "--bars", "4", "a.punk3"}).ok());
    CHECK(parse({"--range", "scene:1", "--bars", "4", "a.punk3"}).ok());
}

TEST_CASE("punk-render: several sets, in order, with the same options", "[punk-render]")
{
    // Issue #472: every path kept, in order; the same path twice is rendered twice.
    const auto r = parse({"a.punk3", "--format", "wav16", "b.punk3", "--out-dir", "renders", "a.punk3"});
    REQUIRE(r.ok());
    CHECK(r.args.sets == std::vector<std::string>{"a.punk3", "b.punk3", "a.punk3"});
    CHECK(r.args.choices.format == ExportFormatChoice::wav16);
    CHECK(r.args.out_dir == "renders");
    CHECK(parse({"-o", "x.wav", "a.punk3"}).ok()); // -o with one set
    CHECK(cli::usage_text().find("[<set.punk3> ...]") != std::string::npos);
}

TEST_CASE("punk-render: the summary of several sets and their exit code", "[punk-render]")
{
    CHECK(cli::summary_text(3, {}) == "3 RENDERED");
    CHECK(cli::summary_text(3, {{"b.punk3", "can't read: not found"}}) ==
          "3 RENDERED, 1 FAILED: b.punk3: can't read: not found");
    CHECK(cli::summary_text(0, {{"a.punk3", "x"}, {"b.punk3", "y"}}) == "0 RENDERED, 2 FAILED: a.punk3: x; b.punk3: y");
    CHECK(cli::summary_text(1, {{"b.punk3", "cancelled"}}, 2) ==
          "1 RENDERED, 1 FAILED: b.punk3: cancelled, 2 NOT RENDERED (CANCELLED)");

    // The worst one: 130 > 2 > 1 > 0.
    CHECK(cli::worst_exit(cli::exit_done, cli::exit_failed) == cli::exit_failed);
    CHECK(cli::worst_exit(cli::exit_usage, cli::exit_failed) == cli::exit_usage);
    CHECK(cli::worst_exit(cli::exit_failed, cli::exit_usage) == cli::exit_usage);
    CHECK(cli::worst_exit(cli::exit_usage, cli::exit_cancelled) == cli::exit_cancelled);
    CHECK(cli::worst_exit(cli::exit_cancelled, cli::exit_done) == cli::exit_cancelled);
    CHECK(cli::worst_exit(cli::exit_done, cli::exit_done) == cli::exit_done);
}

TEST_CASE("punk-render: the range for a set, counted from 1", "[punk-render]")
{
    cli::RenderArgs a;
    const engine::SetState set = set_with(3, 4);

    // Default: SONG.
    auto r = cli::resolve_range(a, set);
    REQUIRE(r.ok());
    CHECK(r.effective == ExportRangeChoice::song);

    a.range = {RangeKind::from, 2};
    r = cli::resolve_range(a, set);
    REQUIRE(r.ok());
    CHECK(r.effective == ExportRangeChoice::from_sel);
    CHECK(r.step == std::optional<std::size_t>{1});

    a.range = {RangeKind::step, 4};
    r = cli::resolve_range(a, set);
    REQUIRE(r.ok());
    CHECK(r.effective == ExportRangeChoice::step);
    CHECK(r.step == std::optional<std::size_t>{3});

    a.range = {RangeKind::step, 5};
    CHECK(cli::resolve_range(a, set).error == "--range step:5: the chain has 4 steps");

    a.range = {RangeKind::scene, 3};
    a.bars = 6;
    r = cli::resolve_range(a, set);
    REQUIRE(r.ok());
    CHECK(r.effective == ExportRangeChoice::scene);
    CHECK(r.scene == set.scenes[2].id);
    CHECK(r.bars == 6);

    a.range = {RangeKind::scene, 4};
    CHECK(cli::resolve_range(a, set).error == "--range scene:4: the set has 3 scenes");

    // --bars with the default range on a set with a chain: SONG, no bars.
    a.range = {};
    CHECK_FALSE(cli::resolve_range(a, set).ok());
}

TEST_CASE("punk-render: an empty chain renders scene 1, as EXPORT", "[punk-render]")
{
    cli::RenderArgs a;
    const engine::SetState set = set_with(2, 0);
    auto r = cli::resolve_range(a, set);
    REQUIRE(r.ok());
    CHECK(r.effective == ExportRangeChoice::scene);
    CHECK(r.scene == set.scenes[0].id);
    CHECK(r.bars == 0); // the scene's own length

    a.range = {RangeKind::song, 0}; // SONG chosen, the chain empty: SCENE, as the panel
    r = cli::resolve_range(a, set);
    REQUIRE(r.ok());
    CHECK(r.effective == ExportRangeChoice::scene);

    a.bars = 2;
    a.range = {};
    r = cli::resolve_range(a, set);
    REQUIRE(r.ok());
    CHECK(r.bars == 2);

    a.bars = 0;
    a.range = {RangeKind::from, 1};
    CHECK_FALSE(cli::resolve_range(a, set).ok());

    a.range = {};
    CHECK(cli::resolve_range(a, set_with(0, 0)).error == "nothing to render: the set has no scenes");
}

TEST_CASE("punk-render: where the mix goes", "[punk-render]")
{
    namespace fs = std::filesystem;
    cli::RenderArgs a;
    const fs::path exports = fs::path("sets") / "exports";

    auto t = cli::output_target(a, exports, ".wav");
    REQUIRE(t.ok());
    CHECK(t.folder == exports);
    CHECK(t.base_name.empty()); // EXPORT's <set> <yyyy-mm-dd hhmm>

    a.out_dir = "renders";
    t = cli::output_target(a, exports, ".wav");
    CHECK(t.folder == fs::path("renders"));
    CHECK(t.base_name.empty());

    a.out_dir.clear();
    a.out = "out/My Mix.WAV";
    t = cli::output_target(a, exports, ".wav");
    REQUIRE(t.ok());
    CHECK(t.folder == fs::path("out"));
    CHECK(t.base_name == "My Mix");

    a.out = "mix";
    t = cli::output_target(a, exports, ".flac");
    REQUIRE(t.ok());
    CHECK(t.folder == fs::path("."));
    CHECK(t.base_name == "mix");

    a.out = "mix.mp3";
    CHECK_FALSE(cli::output_target(a, exports, ".flac").ok());

    a.out = "caf\xC3\xA9.opus"; // UTF-8 in, UTF-8 out
    t = cli::output_target(a, exports, ".opus");
    REQUIRE(t.ok());
    CHECK(t.base_name == "caf\xC3\xA9");
    CHECK(cli::path_utf8(cli::utf8_path("caf\xC3\xA9")) == "caf\xC3\xA9");
}

TEST_CASE("punk-render: SPEECH texts without a render are warned of", "[punk-render]")
{
    engine::SetState set = set_with(1, 1);
    set.tracks.resize(3);
    CHECK(cli::speech_warnings(set).empty());

    engine::SetSound& speech = set.tracks[2].a;
    speech.speech.on = true;
    speech.speech.text = "HELLO THERE";
    const auto warnings = cli::speech_warnings(set);
    REQUIRE(warnings.size() == 1);
    CHECK(warnings[0] == "SPEECH: T03 A HAS WORDS NOT SUNG YET: SILENT");

    engine::SpeechRender sung;
    sung.text = speech.speech.text;
    speech.speech_renders.push_back(sung);
    CHECK(cli::speech_warnings(set).empty());

    // A clip's text on the track, in a scene, without a render.
    engine::SetClip clip;
    clip.id = 5;
    clip.contents.text = "GOODBYE";
    set.clips.push_back(clip);
    set.scenes[0].contents.slots.resize(3, engine::no_clip);
    set.scenes[0].contents.slots[2] = 5;
    REQUIRE(cli::speech_warnings(set).size() == 1);
    sung.text = "GOODBYE";
    speech.speech_renders.push_back(sung);
    CHECK(cli::speech_warnings(set).empty());
}

TEST_CASE("punk-render: the SPEECH warning numbers tracks as the row does", "[punk-render]")
{
    // Issue #476: a row of 3 tracks on engine tracks 2, 0, 1 (moved), and
    // engine track 3 not on the row; --solo, --info and the stems number
    // them as the row does.
    engine::SetState set = set_with(1, 1);
    set.tracks.resize(4);
    set.row.present = true;
    set.row.tracks = {{2, "VOX", 0}, {0, "", 1}, {1, "LEAD", 2}};
    CHECK(cli::row_tracks(set) == std::vector<std::size_t>{2, 0, 1});
    CHECK(cli::row_number(cli::row_tracks(set), 2) == 1);
    CHECK(cli::row_number(cli::row_tracks(set), 3) == std::nullopt);

    set.tracks[2].a.speech.on = true; // row track 1
    set.tracks[2].a.speech.text = "HELLO THERE";
    set.tracks[1].b.speech.on = true; // row track 3
    set.tracks[1].b.speech.text = "GOODBYE";
    auto warnings = cli::speech_warnings(set);
    std::sort(warnings.begin(), warnings.end());
    CHECK(warnings == std::vector<std::string>{"SPEECH: T01 A HAS WORDS NOT SUNG YET: SILENT",
                                               "SPEECH: T03 B HAS WORDS NOT SUNG YET: SILENT"});

    // --solo 1 taps the same track the warning names.
    cli::RenderArgs a;
    a.solo = {1};
    engine::SetState soloed = set;
    REQUIRE(cli::apply_mute_solo(a, soloed).empty());
    CHECK(soloed.channels[2].solo);

    // A track the row doesn't show: no number.
    set.tracks[2].a.speech.on = false;
    set.tracks[1].b.speech.on = false;
    set.tracks[3].a.speech.on = true;
    set.tracks[3].a.speech.text = "AWAY";
    CHECK(cli::speech_warnings(set) == std::vector<std::string>{"SPEECH: T-- A HAS WORDS NOT SUNG YET: SILENT"});

    // Without a row: the engine's tracks.
    set.row = {};
    CHECK(cli::speech_warnings(set) == std::vector<std::string>{"SPEECH: T04 A HAS WORDS NOT SUNG YET: SILENT"});
}

TEST_CASE("punk-render: --mute and --solo take track lists", "[punk-render]")
{
    // Issue #471: from 1, comma-separated, repeats accumulate in order.
    auto r = parse({"--mute", "3,5", "--solo=2", "--mute", "1", "--solo", "7,2", "s.punk3"});
    REQUIRE(r.ok());
    CHECK(r.args.mute == std::vector<std::size_t>{3, 5, 1});
    CHECK(r.args.solo == std::vector<std::size_t>{2, 7, 2});
    CHECK(parse({"s.punk3"}).args.mute.empty());
    CHECK(parse({"s.punk3"}).args.solo.empty());

    for (const char* bad : {"0", "-1", "3,", ",3", "3,,5", "a", "3.5", "3 5", "", "1,x"}) {
        INFO(bad);
        CHECK_FALSE(parse({"--mute", bad, "s.punk3"}).ok());
        CHECK_FALSE(parse({std::string("--solo=") + bad, "s.punk3"}).ok());
    }
    CHECK_FALSE(parse({"s.punk3", "--mute"}).ok()); // no value
    CHECK(cli::usage_text().find("--mute <n,...>") != std::string::npos);
    CHECK(cli::usage_text().find("--solo <n,...>") != std::string::npos);
}

TEST_CASE("punk-render: --mute and --solo over the set's own, as the button", "[punk-render]")
{
    // A row of 4 tracks on engine tracks 0, 5, 2, 9; the set's channels
    // captured up to engine track 5 (the default ones at the end left out).
    engine::SetState set;
    set.row.present = true;
    set.row.tracks = {{0, "A", 0}, {5, "B", 1}, {2, "C", 2}, {9, "D", 3}};
    set.channels.resize(6);
    set.channels[0].solo = true; // the set's own SOLO on row track 1
    set.channels[2].mute = true; // and MUTE on row track 3

    const auto apply = [](engine::SetState s, std::vector<std::size_t> mute, std::vector<std::size_t> solo) {
        cli::RenderArgs a;
        a.mute = std::move(mute);
        a.solo = std::move(solo);
        const std::string error = cli::apply_mute_solo(a, s);
        REQUIRE(error.empty());
        return s;
    };

    // Nothing given: the set as it is.
    CHECK(apply(set, {}, {}) == set);

    // --solo 2: row track 2 (engine 5) soloed; the set's own SOLO and MUTE kept.
    engine::SetState s = apply(set, {}, {2});
    CHECK(s.channels[5].solo);
    CHECK_FALSE(s.channels[5].mute);
    CHECK(s.channels[0].solo);
    CHECK(s.channels[2].mute);

    // --solo 3: the muted track to SOLO, as the button (mute off).
    s = apply(set, {}, {3});
    CHECK(s.channels[2].solo);
    CHECK_FALSE(s.channels[2].mute);

    // --mute 1: the soloed track to MUTE (solo off).
    s = apply(set, {1}, {});
    CHECK(s.channels[0].mute);
    CHECK_FALSE(s.channels[0].solo);

    // Both on one track: the solos first, then the mutes: muted.
    s = apply(set, {2}, {2, 4});
    CHECK(s.channels[5].mute);
    CHECK_FALSE(s.channels[5].solo);
    // Row track 4 is engine track 9, past the captured channels: added.
    REQUIRE(s.channels.size() == 10);
    CHECK(s.channels[9].solo);
    CHECK_FALSE(s.channels[9].mute);
    CHECK(s.channels[7] == engine::SetChannel{});

    // A track the set doesn't have: an error, the set unchanged.
    for (const std::vector<std::size_t>& bad : {std::vector<std::size_t>{5}, std::vector<std::size_t>{1, 5}}) {
        cli::RenderArgs a;
        a.mute = bad;
        engine::SetState t = set;
        CHECK(cli::apply_mute_solo(a, t) == "--mute 5: the set has 4 tracks");
        CHECK(t == set);
        a.mute.clear();
        a.solo = bad;
        CHECK(cli::apply_mute_solo(a, t) == "--solo 5: the set has 4 tracks");
        CHECK(t == set);
    }

    // A set without a row: the engine's tracks, up to the last that holds anything.
    engine::SetState old;
    old.tracks.resize(3);
    old.channels.resize(2);
    s = apply(old, {3}, {});
    REQUIRE(s.channels.size() == 3);
    CHECK(s.channels[2].mute);
    cli::RenderArgs a;
    a.solo = {4};
    CHECK(cli::apply_mute_solo(a, old) == "--solo 4: the set has 3 tracks");
}

TEST_CASE("punk-render: the progress text", "[punk-render]")
{
    ui::ExportRunProgress p;
    CHECK(cli::progress_text(p).empty());
    p.phase = ui::ExportJobPhase::preparing;
    CHECK(cli::progress_text(p) == "PREPARING");
    p.prepare_done = 3;
    p.prepare_total = 10;
    CHECK(cli::progress_text(p) == "PREPARING 3/10");
    p.phase = ui::ExportJobPhase::rendering;
    p.frames_done = 42;
    p.frames_total = 100;
    CHECK(cli::progress_text(p) == "42%");
}

TEST_CASE("punk-render: --bpm reads a tempo from 20 to 300", "[punk-render]")
{
    auto r = parse({"--bpm", "128", "s.punk3"});
    REQUIRE(r.ok());
    REQUIRE(r.args.bpm);
    CHECK(*r.args.bpm == 128.0);
    r = parse({"--bpm=92.5", "s.punk3"});
    REQUIRE(r.ok());
    CHECK(*r.args.bpm == 92.5);
    CHECK(*parse({"--bpm", "20", "s.punk3"}).args.bpm == 20.0);
    CHECK(*parse({"--bpm", "300", "s.punk3"}).args.bpm == 300.0);
    CHECK_FALSE(parse({"s.punk3"}).args.bpm);
    // Read by hand (no floating-point from_chars on macOS): the same doubles.
    CHECK(*parse({"--bpm", "99.9", "s.punk3"}).args.bpm == 99.9);
    CHECK(*parse({"--bpm", "128.125", "s.punk3"}).args.bpm == 128.125);
    CHECK(*parse({"--bpm", "033.30", "s.punk3"}).args.bpm == 33.3);

    for (const char* bad : {"19.99", "300.5", "0", "-120", "+120", "abc", "12O", "", "1e2", "inf", "nan", "120.",
                            "1..2", ".", "1.2.3", "..", "99999999999999.9"}) {
        CAPTURE(bad);
        const auto b = parse({"--bpm", bad, "s.punk3"});
        if (std::string(bad) == "120.") {
            CHECK(b.ok()); // a trailing point is still 120
            continue;
        }
        CHECK_FALSE(b.ok());
    }
    CHECK_FALSE(parse({"s.punk3", "--bpm"}).ok()); // no value
    CHECK(cli::usage_text().find("--bpm") != std::string::npos);
}

TEST_CASE("punk-render: a tempo is shown without trailing zeros", "[punk-render]")
{
    CHECK(cli::tempo_text(128.0) == "128");
    CHECK(cli::tempo_text(92.5) == "92.5");
    CHECK(cli::tempo_text(60.0) == "60");
    CHECK(cli::tempo_text(100.125) == "100.125");
    CHECK(cli::tempo_text(120.33333) == "120.333");
}

TEST_CASE("punk-render: --bpm scales the scenes' TEMPOs with the set's", "[punk-render]")
{
    engine::SetState s = set_with(4, 0);
    s.transport.tempo_bpm = 120.0;
    s.scenes[0].contents.tempo_bpm = engine::SceneContents::no_tempo; // keeps the tempo playing
    s.scenes[1].contents.tempo_bpm = 90.0;                            // a jump
    s.scenes[1].contents.ramp_bars = 0;
    s.scenes[2].contents.tempo_bpm = 150.0; // a ramp over 4 bars
    s.scenes[2].contents.ramp_bars = 4;
    s.scenes[3].contents.tempo_bpm = 240.0;
    s.scenes[3].contents.ramp_bars = 2;

    engine::SetState half = s;
    CHECK(cli::apply_tempo(half, 60.0).empty());
    CHECK(half.transport.tempo_bpm == 60.0);
    CHECK_FALSE(half.scenes[0].contents.has_tempo());
    CHECK(half.scenes[1].contents.tempo_bpm == 45.0);
    CHECK(half.scenes[2].contents.tempo_bpm == 75.0);
    CHECK(half.scenes[3].contents.tempo_bpm == 120.0);
    for (std::size_t i = 0; i < s.scenes.size(); ++i) {
        CHECK(half.scenes[i].contents.ramp_bars == s.scenes[i].contents.ramp_bars); // ramps keep their bars
    }
    CHECK(half.chain == s.chain);

    // Faster: a scaled TEMPO past the set's range is played at its edge,
    // and named.
    engine::SetState fast = s;
    const auto warnings = cli::apply_tempo(fast, 180.0);
    CHECK(fast.transport.tempo_bpm == 180.0);
    CHECK(fast.scenes[1].contents.tempo_bpm == 135.0);
    CHECK(fast.scenes[2].contents.tempo_bpm == 225.0);
    CHECK(fast.scenes[3].contents.tempo_bpm == 300.0);
    CHECK(warnings == std::vector<std::string>{"SCENE 4 TEMPO 360 BPM: PLAYED AT 300"});

    // The same tempo changes nothing.
    engine::SetState same = s;
    CHECK(cli::apply_tempo(same, 120.0).empty());
    CHECK(same.scenes == s.scenes);
    CHECK(same.transport == s.transport);
}

// ---- --info (issue #473) ------------------------------------------------------

namespace {

juce::var parse_json(const std::string& line)
{
    juce::var v;
    REQUIRE(juce::JSON::parse(juce::String::fromUTF8(line.c_str()), v).wasOk());
    return v;
}

std::string text_of(const juce::var& v)
{
    return v.toString().toStdString();
}

} // namespace

TEST_CASE("punk-render: --info takes several sets and no render options", "[punk-render]")
{
    auto r = parse({"--info", "a.punk3", "b.punk3", "c.punk3"});
    REQUIRE(r.ok());
    CHECK(r.args.info);
    CHECK(r.args.sets.size() == 3);
    CHECK(parse({"--info", "--bpm", "90", "--mute", "1", "--solo", "2", "-q", "a.punk3"}).ok());
    CHECK(parse({"--info"}).error == "no set given");
    CHECK(parse({"--info=1", "a.punk3"}).error == "--info takes no value");
    for (const std::vector<std::string>& bad :
         {std::vector<std::string>{"-o", "x.wav"}, {"--out-dir", "d"}, {"--range", "song"}, {"--bars", "4"},
          {"--format", "mp3"}, {"--rate", "44100"}, {"--tail", "2"}, {"--stems"}, {"--normalize"},
          {"--overwrite"}}) {
        std::vector<std::string> args{"--info"};
        args.insert(args.end(), bad.begin(), bad.end());
        args.push_back("a.punk3");
        INFO(bad.front());
        CHECK(parse(args).error == "--info renders nothing: " + bad.front() + " is a render's option");
    }
    // Without --info a render's options are fine.
    CHECK(parse({"--stems", "a.punk3"}).ok());
    CHECK(cli::usage_text().find("--info") != std::string::npos);
}

TEST_CASE("punk-render: JSON strings are escaped, UTF-8 kept", "[punk-render]")
{
    const auto quoted = [](std::string_view s) {
        std::string out;
        cli::append_json_string(out, s);
        return out;
    };
    CHECK(quoted("KICK") == "\"KICK\"");
    CHECK(quoted("A \"B\" C\\D") == "\"A \\\"B\\\" C\\\\D\"");
    CHECK(quoted("1\n2\t3\r") == "\"1\\n2\\t3\\r\"");
    CHECK(quoted(std::string_view("\x01\x1f\x7f", 3)) == "\"\\u0001\\u001f\\u007f\"");
    CHECK(quoted("\xC3\x91U\xC3\x9C \xE2\x99\xAA \xF0\x9F\x8E\xB5") == "\"\xC3\x91U\xC3\x9C \xE2\x99\xAA \xF0\x9F\x8E\xB5\"");
    // Not UTF-8: each bad byte is U+FFFD.
    CHECK(quoted("a\xFF" "b") == "\"a\xEF\xBF\xBD" "b\"");
    CHECK(quoted("a\xC3") == "\"a\xEF\xBF\xBD\"");                 // cut short
    CHECK(quoted("\xC0\xAF") == "\"\xEF\xBF\xBD\xEF\xBF\xBD\"");     // overlong
    CHECK(quoted("\xED\xA0\x80") == "\"\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\""); // a surrogate
    CHECK(cli::json_number(120.0) == "120");
    CHECK(cli::json_number(92.5) == "92.5");
    CHECK(cli::json_number(8.4) == "8.4");
}

TEST_CASE("punk-render: --info's JSON for a set", "[punk-render]")
{
    engine::SetState s;
    s.transport.tempo_bpm = 100.0;
    s.transport.beats_per_bar = 3;
    s.transport.beat_unit = 4;
    s.tracks.resize(4);
    s.tracks[0].a.audio = test::dc_sample(0.25f, 480);
    s.tracks[1].a.osc.wave = engine::OscWave::sine;
    s.tracks[2].a.speech.on = true;
    s.tracks[2].a.speech.text = "HELLO \"WORLD\"";
    s.tracks[2].b.keymap.emplace_back();
    s.channels.resize(4);
    s.channels[1].mute = true;
    s.channels[3].solo = true;
    // The row: engine track 3 first, then 1 (no name), then 2; 4 is not on it.
    s.row.present = true;
    const std::string vox = "VOX \"Q\" \\ \xC3\x91\xC3\x9C";
    s.row.tracks = {{2, vox, 0}, {0, "", 1}, {1, "LEAD", 2}};

    engine::SetClip clip;
    clip.id = 5;
    clip.contents.beats = 7;
    clip.contents.text = "BYE";
    s.clips.push_back(clip);
    engine::SpeechRender sung;
    sung.text = "BYE"; // the clip's text has a render: not listed
    s.tracks[2].a.speech_renders.push_back(sung);

    engine::SetScene intro;
    intro.id = 10;
    intro.contents.name = "INTRO";
    intro.contents.beats = 6; // 2 bars of 3/4
    engine::SetScene drop;
    drop.id = 11;
    drop.contents.name = "DROP";
    drop.contents.slots = {engine::no_clip, engine::no_clip, 5}; // AUTO: the clip's 7 beats, 3 bars
    drop.contents.tempo_bpm = 150.0;
    s.scenes = {intro, drop};
    s.chain.steps = {{10, 0, 2}, {11, 1, 1}};

    const std::string line = cli::set_info_json(s, "C:/sets/my \"set\".punk3", 48000.0);
    CHECK(line.find('\n') == std::string::npos);
    const juce::var v = parse_json(line);
    CHECK(text_of(v["file"]) == "C:/sets/my \"set\".punk3");
    CHECK(v["version"].isVoid());
    CHECK(static_cast<double>(v["tempo"]) == 100.0);
    CHECK(text_of(v["time_signature"]) == "3/4");
    CHECK(static_cast<int>(v["rate"]) == 48000);
    // The chain once: 2 bars x 2 at 100 BPM (7.2 s), then 1 bar at 150 (1.2 s).
    CHECK(static_cast<int>(v["song"]["bars"]) == 5);
    CHECK(text_of(v["song"]["length"]) == "0:08");
    CHECK(static_cast<double>(v["song"]["seconds"]) == Catch::Approx(8.4).margin(0.001));

    const juce::var tracks = v["tracks"];
    REQUIRE(tracks.size() == 3);
    CHECK(static_cast<int>(tracks[0]["number"]) == 1);
    CHECK(text_of(tracks[0]["name"]) == vox);
    CHECK(text_of(tracks[0]["a"]) == "speech");
    CHECK(text_of(tracks[0]["b"]) == "keymap");
    CHECK(text_of(tracks[1]["name"]) == "TRACK 02");
    CHECK(text_of(tracks[1]["a"]) == "sample");
    CHECK(text_of(tracks[1]["b"]) == "none");
    CHECK_FALSE(static_cast<bool>(tracks[1]["muted"]));
    CHECK(text_of(tracks[2]["name"]) == "LEAD");
    CHECK(text_of(tracks[2]["a"]) == "osc");
    CHECK(static_cast<bool>(tracks[2]["muted"]));
    CHECK_FALSE(static_cast<bool>(tracks[2]["soloed"]));

    const juce::var scenes = v["scenes"];
    REQUIRE(scenes.size() == 2);
    CHECK(static_cast<int>(scenes[0]["number"]) == 1);
    CHECK(text_of(scenes[0]["name"]) == "INTRO");
    CHECK(static_cast<int>(scenes[0]["bars"]) == 2);
    CHECK(scenes[0]["tempo"].isVoid());
    CHECK(static_cast<int>(scenes[1]["bars"]) == 3);
    CHECK(static_cast<double>(scenes[1]["tempo"]) == 150.0);

    const juce::var chain = v["chain"];
    REQUIRE(chain.size() == 2);
    CHECK(static_cast<int>(chain[0]["scene"]) == 1);
    CHECK(static_cast<int>(chain[0]["bars"]) == 2);
    CHECK(static_cast<int>(chain[0]["repeat"]) == 2);
    CHECK(static_cast<int>(chain[1]["scene"]) == 2);
    CHECK(static_cast<int>(chain[1]["bars"]) == 1);

    const juce::var unsung = v["speech_unsung"];
    REQUIRE(unsung.size() == 1);
    CHECK(static_cast<int>(unsung[0]["track"]) == 1); // engine track 3 is the row's first
    CHECK(text_of(unsung[0]["sound"]) == "A");
    CHECK(text_of(unsung[0]["text"]) == "HELLO \"WORLD\"");

    // --mute / --solo applied first are shown, by the row's numbers.
    cli::RenderArgs a;
    a.solo = {2};
    REQUIRE(cli::apply_mute_solo(a, s).empty());
    const juce::var after = parse_json(cli::set_info_json(s, "x", 48000.0));
    CHECK(static_cast<bool>(after["tracks"][1]["soloed"]));
}

TEST_CASE("punk-render: --info on a set without a row or a chain", "[punk-render]")
{
    engine::SetState s = set_with(1, 0);
    s.tracks.resize(2);
    s.channels.resize(3);
    const juce::var v = parse_json(cli::set_info_json(s, "x", 48000.0));
    CHECK(static_cast<int>(v["song"]["bars"]) == 0);
    CHECK(text_of(v["song"]["length"]) == "0:00");
    CHECK(v["chain"].size() == 0);
    REQUIRE(v["tracks"].size() == 3); // the engine's tracks: as many as the channels
    CHECK(text_of(v["tracks"][2]["name"]) == "TRACK 03");
    CHECK(v["speech_unsung"].size() == 0);
    CHECK(parse_json(cli::set_info_json(engine::SetState{}, "x", 48000.0))["tracks"].size() == 1);
}
