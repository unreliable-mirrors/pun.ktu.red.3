// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// punk-render's plain part (issue #469, ADR 0492): the command line, the
// range for a set, the output's name, the SPEECH warnings, the progress text.

#include <pun/cli/render_args.hpp>

#include <pun/engine/speech_sound.hpp>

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
    CHECK(parse({"a.punk3", "b.punk3"}).error == "one set at a time (2 given)"); // several sets: issue #472
    CHECK(parse({"--bpm", "90", "a.punk3"}).error == "unknown option --bpm");    // issue #470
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
