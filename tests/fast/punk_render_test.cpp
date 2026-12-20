// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// punk-render end to end (issue #469, ADR 0492): the real program run on a
// small set saved to a temp folder. Its file is EXPORT's: the same samples
// as the EXPORT panel's job (export_job_spec + ExportJob) gives for the same
// set and choices. Plus -o, --stems, --overwrite and the exit codes, and
// --bpm (issue #470).

#include "ExportJob.h"

#include "support/temp_path.hpp"
#include "support/test_samples.hpp"
#include "support/wav_file.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/platform/export_writer.hpp>
#include <pun/platform/set_file.hpp>
#include <pun/ui/export_panel.hpp>

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifndef PUN_PUNK_RENDER_EXE
#error "PUN_PUNK_RENDER_EXE: the path of punk-render, set by tests/CMakeLists.txt"
#endif

using namespace pun;
namespace fs = std::filesystem;

namespace {

engine::ClipNote note(std::uint8_t pitch, engine::ClipTick start, engine::ClipTick length)
{
    engine::ClipNote n;
    n.pitch = pitch;
    n.start = start;
    n.length = length;
    n.velocity = 100;
    return n;
}

// Track 1 a held DC, track 2 a sine on the beats; one 1-bar scene played
// twice by the chain, at 240 BPM (2 s). Short samples: a short PREPARING.
engine::SetState small_set(double tempo_bpm = 240.0)
{
    engine::EngineConfig config = test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    engine::Engine engine(config);
    engine.prepare(48000.0, 256);
    engine.publish(0, test::sampler_snapshot(test::dc_sample(0.25f, 48000), 60, test::instant_envelope()));
    engine.publish(1, test::sampler_snapshot(test::sine_sample(440.0, 48000.0, 0.25), 69, {}));
    engine::ClipContents held;
    held.beats = 4;
    held.notes.push_back(note(60, 0, 3840));
    engine::ClipContents beats;
    beats.beats = 4;
    for (engine::ClipTick s = 0; s < 3840u; s += 960) {
        beats.notes.push_back(note(69, s, 480));
    }
    const auto a = engine.clip_store().create(held);
    const auto b = engine.clip_store().create(beats);
    engine::SceneContents sc;
    sc.slots = {a, b};
    const auto scene = engine.create_scene(sc);
    REQUIRE(engine.append_chain_step(scene, 0, 2));
    engine::SetState s = engine.capture_set();
    s.transport.tempo_bpm = tempo_bpm;
    s.row.present = true;
    s.row.tracks = {{0, "KICK", 0}, {1, "SINE", 1}};
    return s;
}

struct Run {
    int exit_code = -1;
    std::vector<std::string> lines; // stdout
};

Run run(const std::vector<std::string>& arguments)
{
    juce::StringArray command;
    command.add(juce::String(PUN_PUNK_RENDER_EXE));
    for (const auto& a : arguments) {
        command.add(juce::String::fromUTF8(a.c_str()));
    }
    juce::ChildProcess p;
    REQUIRE(p.start(command, juce::ChildProcess::wantStdOut));
    const juce::String out = p.readAllProcessOutput();
    REQUIRE(p.waitForProcessToFinish(120000));
    Run r;
    r.exit_code = static_cast<int>(p.getExitCode());
    juce::StringArray lines;
    lines.addLines(out);
    lines.removeEmptyStrings();
    for (const auto& l : lines) {
        r.lines.push_back(l.trim().toStdString());
    }
    return r;
}

std::string utf8(const fs::path& p)
{
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

fs::path path_of(const std::string& s)
{
    return fs::path(std::u8string(s.begin(), s.end()));
}

struct Folder {
    fs::path path = test::unique_temp_path("punk-render");
    Folder() { fs::create_directories(path); }
    ~Folder()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

} // namespace

TEST_CASE("punk-render renders a set as EXPORT does", "[punk-render]")
{
    Folder tmp;
    const fs::path set_path = tmp.path / "smoke set.punk3";
    REQUIRE(platform::SetFile::write(set_path, small_set()));

    // EXPORT's job, in this process, on the set as read from the file.
    auto read = platform::SetFile::read(set_path);
    REQUIRE(read);
    ui::ExportChoices choices;
    choices.format = ui::ExportFormatChoice::wav32f;
    const fs::path in_process = tmp.path / "in-process";
    app::ExportJob job(app::export_job_spec(std::move(*read.state), choices, ui::ExportRangeChoice::song,
                                            std::nullopt, engine::no_scene, 0, 48000.0, in_process, "SMOKE SET",
                                            platform::ExportStamp{2026, 12, 20, 12, 0}));
    const app::ExportOutcome expected = job.run_here();
    REQUIRE(expected.status == app::ExportOutcome::Status::done);
    const test::WavInfo want = test::read_wav(expected.mix);

    // The program.
    const fs::path out = tmp.path / "out";
    const Run r = run({"--format", "wav32f", "--out-dir", utf8(out), "-q", utf8(set_path)});
    REQUIRE(r.exit_code == 0);
    REQUIRE(r.lines.size() == 1);
    const fs::path mix = path_of(r.lines[0]);
    CHECK(mix.parent_path() == out);
    CHECK(mix.extension() == ".wav");
    CHECK(utf8(mix.filename()).rfind("SMOKE SET ", 0) == 0); // EXPORT's <set> <yyyy-mm-dd hhmm>
    REQUIRE(fs::is_regular_file(mix));
    const test::WavInfo got = test::read_wav(mix);
    CHECK(got.format_tag == 3); // 32-bit float
    CHECK(got.sample_rate == 48000);
    CHECK(got.audio.frames() == 96000); // 2 bars at 240 BPM, no tail
    CHECK(got.audio == want.audio);     // the same samples, bit for bit (the render is deterministic)
}

TEST_CASE("punk-render: -o, --stems, --overwrite and the exit codes", "[punk-render]")
{
    Folder tmp;
    const fs::path set_path = tmp.path / "set.punk3";
    REQUIRE(platform::SetFile::write(set_path, small_set()));
    const fs::path out = tmp.path / "renders";
    const fs::path mix = out / "mix.wav";

    // -o with the stems: the mix, then the playing tracks and MASTER (the
    // silent tracks left out), in a folder named as the mix.
    Run r = run({"-o", utf8(mix), "--stems", "--format", "wav16", "-q", utf8(set_path)});
    REQUIRE(r.exit_code == 0);
    REQUIRE(r.lines.size() == 4);
    CHECK(path_of(r.lines[0]) == mix);
    CHECK(path_of(r.lines[1]) == out / "mix" / "01 KICK.wav");
    CHECK(path_of(r.lines[2]) == out / "mix" / "02 SINE.wav");
    CHECK(path_of(r.lines[3]) == out / "mix" / "MASTER.wav");
    for (const auto& l : r.lines) {
        CHECK(fs::is_regular_file(path_of(l)));
    }
    CHECK(test::read_wav(mix).bits_per_sample == 16);

    // Again: numbered, as EXPORT; with --overwrite: replaced.
    r = run({"-o", utf8(mix), "-q", utf8(set_path)});
    REQUIRE(r.exit_code == 0);
    REQUIRE(r.lines.size() == 1);
    CHECK(path_of(r.lines[0]) == out / "mix 2.wav");
    r = run({"-o", utf8(mix), "--overwrite", "--format", "wav32f", "-q", utf8(set_path)});
    REQUIRE(r.exit_code == 0);
    REQUIRE(r.lines.size() == 1);
    CHECK(path_of(r.lines[0]) == mix);
    CHECK(test::read_wav(mix).format_tag == 3); // the float file replaced the 16-bit one

    // 2: bad arguments, a set that can't be read, a range the set doesn't have.
    // Nothing is written.
    const fs::path none = tmp.path / "none";
    CHECK(run({"--format", "aiff", utf8(set_path)}).exit_code == 2);
    CHECK(run({"--out-dir", utf8(none), utf8(tmp.path / "missing.punk3")}).exit_code == 2);
    CHECK(run({"--out-dir", utf8(none), "--range", "step:3", utf8(set_path)}).exit_code == 2);
    CHECK(run({"--out-dir", utf8(none), utf8(set_path), utf8(set_path)}).exit_code == 2);
    CHECK_FALSE(fs::exists(none));
    const fs::path not_a_set = tmp.path / "not a set.punk3";
    {
        std::ofstream f(not_a_set, std::ios::binary);
        f << "hello";
    }
    CHECK(run({"--out-dir", utf8(none), utf8(not_a_set)}).exit_code == 2);

    // --help, --version: 0.
    Run v = run({"--version"});
    CHECK(v.exit_code == 0);
    REQUIRE(v.lines.size() == 1);
    CHECK(v.lines[0].rfind("punk-render ", 0) == 0);
    CHECK(run({"--help"}).exit_code == 0);
}

TEST_CASE("punk-render --bpm renders the set at another tempo", "[punk-render]")
{
    // The set at 120 BPM: 2 bars, 4 s; at --bpm 60 twice as long (the song
    // range is whole bars, no tail). The set file is not changed.
    Folder tmp;
    const fs::path set_path = tmp.path / "tempo set.punk3";
    REQUIRE(platform::SetFile::write(set_path, small_set(120.0)));
    const auto before = fs::last_write_time(set_path);

    Run r = run({"--format", "wav16", "--out-dir", utf8(tmp.path / "as saved"), "-q", utf8(set_path)});
    REQUIRE(r.exit_code == 0);
    REQUIRE(r.lines.size() == 1);
    const auto at_120 = test::read_wav(path_of(r.lines[0])).audio.frames();
    CHECK(at_120 == 192000);

    r = run({"--bpm", "60", "--format", "wav16", "--out-dir", utf8(tmp.path / "slower"), "-q", utf8(set_path)});
    REQUIRE(r.exit_code == 0);
    REQUIRE(r.lines.size() == 1);
    const fs::path mix = path_of(r.lines[0]);
    CHECK(utf8(mix.filename()).rfind("TEMPO SET 60 BPM ", 0) == 0); // <set> <tempo> BPM <yyyy-mm-dd hhmm>
    CHECK(test::read_wav(mix).audio.frames() == 2 * at_120);
    CHECK(fs::last_write_time(set_path) == before);

    // With -o the name is used as given.
    const fs::path named = tmp.path / "named.wav";
    r = run({"--bpm=92.5", "-o", utf8(named), "--format", "wav16", "-q", utf8(set_path)});
    REQUIRE(r.exit_code == 0);
    REQUIRE(r.lines.size() == 1);
    CHECK(path_of(r.lines[0]) == named);

    // Out of range, not a number: 2, nothing written.
    const fs::path none = tmp.path / "none";
    CHECK(run({"--bpm", "1000", "--out-dir", utf8(none), utf8(set_path)}).exit_code == 2);
    CHECK(run({"--bpm", "fast", "--out-dir", utf8(none), utf8(set_path)}).exit_code == 2);
    CHECK_FALSE(fs::exists(none));
}
