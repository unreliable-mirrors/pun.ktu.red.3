// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The EXPORT panel (issue #160; ADR 0182): what it offers (the empty chain,
// no selection), the length and size texts, the settings file, the progress
// text; the export job end to end (a small set into a temp folder: the mix
// and the stems, the silent tracks left out, cancel leaving nothing); and
// (slow) the live engine keeping its deadline while an export runs.

#include "ExportJob.h"

#include "support/temp_path.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/engine.hpp>
#include <pun/engine/scene.hpp>
#include <pun/platform/export_writer.hpp>
#include <pun/ui/export_panel.hpp>
#include <pun/ui/song_chain.hpp>

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <thread>
#include <vector>

using namespace pun;
using ui::ExportChoices;
using ui::ExportRangeChoice;
using ui::ExportTailChoice;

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

engine::EngineConfig manual_config()
{
    engine::EngineConfig config = test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

struct SmallSet {
    engine::SetState state;
    engine::SceneId scene = engine::no_scene;
};

// Tracks 1 (DC) and 2 (a 440 Hz sine on the beats) play; tracks 3.. are
// empty (silent). The TRACKS row names them KICK and SINE. At 240 BPM a bar
// is 1 s; the chain is the scene x `repeat` (`bars` bars each).
SmallSet small_set(std::uint32_t bars = 1, std::uint32_t repeat = 2)
{
    engine::Engine engine(manual_config());
    engine.prepare(48000.0, 256);
    engine.publish(0, test::sampler_snapshot(test::dc_sample(0.25f, 480000), 60, test::instant_envelope()));
    engine.publish(1, test::sampler_snapshot(test::a440_sample(), 69, {}));
    engine::ClipContents held;
    held.beats = bars * 4;
    held.notes.push_back(note(60, 0, 3840 * bars));
    engine::ClipContents beats;
    beats.beats = bars * 4;
    for (engine::ClipTick s = 0; s < 3840u * bars; s += 960) {
        beats.notes.push_back(note(69, s, 480));
    }
    const auto a = engine.clip_store().create(held);
    const auto b = engine.clip_store().create(beats);
    engine::SceneContents sc;
    sc.slots = {a, b};
    SmallSet s;
    s.scene = engine.create_scene(sc);
    REQUIRE(engine.append_chain_step(s.scene, 0, repeat));
    s.state = engine.capture_set();
    s.state.transport.tempo_bpm = 240.0;
    s.state.row.present = true;
    s.state.row.tracks = {{0, "KICK", 0}, {1, "SINE", 1}};
    return s;
}

app::ExportJobSpec spec_for(const SmallSet& set, const std::filesystem::path& folder, bool stems)
{
    ExportChoices c;
    c.stems = stems;
    app::ExportJobSpec spec;
    spec.set = set.state;
    spec.render = ui::export_render_settings(c, ExportRangeChoice::song, std::nullopt, set.scene, 0, 48000.0);
    spec.render.pitch_range_semitones = 0; // the clips' keys only: a short PREPARING
    spec.write.folder = folder;
    spec.write.set_name = "TEST SET";
    spec.write.stamp = platform::ExportStamp{2026, 11, 26, 14, 30};
    spec.write.source_rate = 48000.0;
    spec.track_names = ui::export_track_names(spec.set.row, 16);
    return spec;
}

std::vector<std::string> names_in(const std::filesystem::path& folder)
{
    std::vector<std::string> names;
    if (std::filesystem::exists(folder)) {
        for (const auto& e : std::filesystem::directory_iterator(folder)) {
            names.push_back(e.path().filename().string());
        }
    }
    std::sort(names.begin(), names.end());
    return names;
}

constexpr std::uint32_t block = 256; // the live check's device
constexpr double rate = 48000.0;

bool wait_for(const std::function<bool()>& done, double seconds)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (!done()) {
        if (std::chrono::steady_clock::now() > end) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

} // namespace

TEST_CASE("export panel: the ranges offered, with an empty chain and without a selection", "[ui][export]")
{
    // A chain, a step selected, a scene: everything; the choice is used.
    for (std::size_t i = 0; i < ui::export_range_count; ++i) {
        const auto c = static_cast<ExportRangeChoice>(i);
        const auto o = ui::export_range_options(c, false, true, true, false);
        CHECK(o.offered == std::array<bool, 4>{true, true, true, true});
        CHECK(o.effective == c);
        CHECK(o.can_render);
        CHECK(o.render_reason.empty());
    }
    // No selection: FROM SEL and STEP need one; a choice of them falls back to SONG.
    {
        const auto o = ui::export_range_options(ExportRangeChoice::step, false, false, true, false);
        CHECK(o.offered == std::array<bool, 4>{true, false, false, true});
        CHECK(o.reasons[1] == "NO STEP");
        CHECK(o.reasons[2] == "NO STEP");
        CHECK(o.effective == ExportRangeChoice::song);
        CHECK(o.can_render);
    }
    // The empty chain: only SCENE (the selected or playing scene).
    {
        const auto o = ui::export_range_options(ExportRangeChoice::song, true, false, true, false);
        CHECK(o.offered == std::array<bool, 4>{false, false, false, true});
        CHECK(o.reasons[0] == "NO CHAIN");
        CHECK(o.effective == ExportRangeChoice::scene);
        CHECK(o.can_render);
    }
    // The empty chain and no scene: nothing to export.
    {
        const auto o = ui::export_range_options(ExportRangeChoice::song, true, false, false, false);
        CHECK(o.offered == std::array<bool, 4>{false, false, false, false});
        CHECK(o.reasons[3] == "NO SCENE");
        CHECK_FALSE(o.can_render);
        CHECK(o.render_reason == "NOTHING TO EXPORT");
    }
    // A chain but no scene: SCENE greyed, SONG used.
    {
        const auto o = ui::export_range_options(ExportRangeChoice::scene, false, false, false, false);
        CHECK_FALSE(o.offered[3]);
        CHECK(o.effective == ExportRangeChoice::song);
    }
    // One export at a time: RENDER greyed while one runs.
    {
        const auto o = ui::export_range_options(ExportRangeChoice::song, false, false, true, true);
        CHECK_FALSE(o.can_render);
        CHECK(o.render_reason == "EXPORTING");
    }
}

TEST_CASE("export panel: the range's bars, the length and the size texts", "[ui][export]")
{
    // Each range at its scenes' tempos (issue #339), from a live model.
    engine::Engine engine(manual_config());
    ui::ViewModel model(engine, [&](const engine::Command& c) { return engine.push_command(c); });
    engine::SceneContents c;
    const auto plain = engine.create_scene(c);
    c.tempo_bpm = 60.0;
    const auto slow = engine.create_scene(c);
    REQUIRE(engine.append_chain_step(plain, 4, 1));
    REQUIRE(engine.append_chain_step(slow, 8, 2));
    REQUIRE(engine.append_chain_step(plain, 2, 1));
    const auto seconds = [&](ExportRangeChoice range, std::optional<std::size_t> selected, engine::SceneId scene = 0,
                             std::uint32_t bars = 0) {
        return ui::export_range_seconds(range, model, selected, scene, bars);
    };
    CHECK(seconds(ExportRangeChoice::song, std::nullopt) == 8.0 + 64.0 + 8.0);
    CHECK(seconds(ExportRangeChoice::from_sel, 2) == 8.0); // at the tempo step 2 leaves
    CHECK(seconds(ExportRangeChoice::from_sel, std::nullopt) == 0.0);
    CHECK(seconds(ExportRangeChoice::step, 0) == 8.0);
    CHECK(seconds(ExportRangeChoice::step, 7) == 0.0);
    CHECK(seconds(ExportRangeChoice::scene, std::nullopt, plain, 8) == 16.0);
    CHECK(seconds(ExportRangeChoice::scene, std::nullopt, slow, 8) == 32.0);

    const double s = 44.0;
    CHECK(ui::export_length_text(s, ExportTailChoice::off) == "0:44");
    CHECK(ui::export_length_text(s, ExportTailChoice::s4) == "0:48");
    CHECK(ui::export_length_text(204.0, ExportTailChoice::s2) == "3:26");
    CHECK(ui::export_length_text(s, ExportTailChoice::until_silence) == "0:44 + TAIL");
    CHECK(ui::export_estimate_seconds(s, ExportTailChoice::until_silence) == 44.5);
    CHECK(ui::export_estimate_seconds(s, ExportTailChoice::s2) == 46.0);

    // WAV 24 at 48 kHz: 288000 bytes a second, plus the header (exact).
    const platform::ExportFormat wav24{platform::ExportType::wav, platform::ExportDepth::int24, 0.0};
    const auto bytes = platform::estimate_export_bytes(44.0, 2, wav24, 48000.0, 0);
    CHECK(bytes == 44u * 288000u + platform::wav_header_bytes);
    CHECK(ui::export_size_text(bytes, false) == "12 MB");
    CHECK(ui::export_size_text(1500, false) == "2 KB");
    CHECK(ui::export_size_text(1536ull * 1024 * 1024, true) == "~1.5 GB");
    CHECK(ui::export_size_text(41ull * 1024 * 1024, true) == "~41 MB");
    CHECK(ui::export_bars_text(1) == "1 BAR");
    CHECK(ui::export_bars_text(8) == "8 BARS");
    CHECK(ui::export_bars_after(1, -1) == 1);
    CHECK(ui::export_bars_after(8, 1) == 9);
    CHECK(ui::export_bars_after(256, 1) == 256);

    // The folder, shortened.
    CHECK(ui::shorten_folder("C:\\sets\\exports", 40) == "C:\\sets\\exports");
    CHECK(ui::shorten_folder("C:\\Users\\user\\Documents\\pun.ktu.red.3\\sets\\exports", 34) ==
          "C:\\...\\pun.ktu.red.3\\sets\\exports");
    CHECK(ui::shorten_folder("C:\\Users\\user\\Documents\\pun.ktu.red.3\\sets\\exports", 20) == "C:\\...\\sets\\exports");
    CHECK(ui::shorten_folder("C:\\a\\averyveryverylongfoldername", 16).size() <= 16);

    // The stems note, only with the master COMP or LIMIT on.
    CHECK(ui::export_stems_note(true, false, false).empty());
    CHECK(ui::export_stems_note(false, true, true).empty());
    CHECK(ui::export_stems_note(true, false, true) == "MASTER LIMIT ON: THE STEMS ADD UP TO THE MASTER'S INPUT");
    CHECK(ui::export_stems_note(true, true, true) ==
          "MASTER COMP AND LIMIT ON: THE STEMS ADD UP TO THE MASTER'S INPUT");
    // SOLO ON while any track is soloed (issue #177, ADR 0203).
    CHECK(ui::export_solo_note(true) == "SOLO ON");
    CHECK(ui::export_solo_note(false).empty());

    // The words.
    CHECK(ui::export_format_word(ui::ExportFormatChoice::wav32f) == "WAV 32F");
    CHECK(ui::export_rate_word(ui::ExportRateChoice::r44100) == "44.1");
    CHECK(ui::export_tail_word(ExportTailChoice::until_silence) == "UNTIL SILENCE");
    CHECK(ui::export_range_word(ExportRangeChoice::from_sel) == "FROM SEL");
    CHECK(ui::export_rate_hz(ui::ExportRateChoice::set) == 0.0);
    CHECK(ui::export_rate_hz(ui::ExportRateChoice::r96000) == 96000.0);
    CHECK(ui::export_format_bits(ui::ExportFormatChoice::flac16) == 16);
    CHECK(ui::export_is_flac(ui::ExportFormatChoice::flac24));
    CHECK_FALSE(ui::export_is_flac(ui::ExportFormatChoice::wav24));
}

// Issue #361, ADR 0386.
TEST_CASE("export panel: MP3 320 has no 96 kHz, says when SET is brought down, and has no stems note", "[ui][export]")
{
    using ui::ExportFormatChoice;
    using ui::ExportRateChoice;
    CHECK(ui::export_format_word(ExportFormatChoice::mp3_320) == "MP3 320");
    for (std::size_t f = 0; f < ui::export_format_count; ++f) {
        const auto format = static_cast<ExportFormatChoice>(f);
        const bool mp3 = format == ExportFormatChoice::mp3_320;
        CHECK(ui::export_is_mp3(format) == mp3);
        CHECK_FALSE((mp3 && ui::export_is_flac(format)));
        // 96 is dim for MP3 and goes out at 48; the rest are offered (Opus
        // below).
        for (std::size_t k = 0; k < ui::export_rate_count; ++k) {
            const auto rate_choice = static_cast<ExportRateChoice>(k);
            const bool opus = ui::export_is_opus(format) && rate_choice != ExportRateChoice::r48000;
            const bool dim = (mp3 && rate_choice == ExportRateChoice::r96000) || opus;
            CHECK(ui::export_rate_reason(format, rate_choice) == (dim ? (opus ? "ONLY 48" : "MAX 48") : ""));
            CHECK(ui::export_effective_rate(format, rate_choice) == (dim ? ExportRateChoice::r48000 : rate_choice));
        }
    }

    // The line, with the writer's own rate.
    ExportChoices c;
    const auto line = [&](double set_rate) {
        const platform::ExportFormat f{ui::export_is_mp3(c.format) ? platform::ExportType::mp3 : platform::ExportType::wav,
                                       platform::ExportDepth::int24, ui::export_rate_hz(c.rate)};
        return ui::export_rate_note(c, set_rate, platform::export_rate(f, set_rate));
    };
    CHECK(line(96000.0).empty()); // WAV
    c.format = ExportFormatChoice::mp3_320;
    CHECK(line(96000.0) == "MP3 AT 48 KHZ (SET IS 96)");
    CHECK(line(88200.0) == "MP3 AT 44.1 KHZ (SET IS 88.2)");
    CHECK(line(192000.0) == "MP3 AT 48 KHZ (SET IS 192)");
    CHECK(line(48000.0).empty());
    CHECK(line(44100.0).empty());
    CHECK(line(0.0).empty());
    c.rate = ExportRateChoice::r44100; // asked for: nothing to say
    CHECK(line(96000.0).empty());

    // MP3 stems add up only roughly: no promise.
    CHECK(ui::export_stems_note(true, true, true, true).empty());

    // Two minutes: 4.8 million bytes, no ~.
    const platform::ExportFormat mp3{platform::ExportType::mp3, platform::ExportDepth::int24, 0.0};
    CHECK(ui::export_size_text(platform::estimate_export_bytes(120.0, 2, mp3, 48000.0, 0), false) == "5 MB");

    // Remembered, with the rate that was chosen.
    c.rate = ExportRateChoice::r96000;
    CHECK(ui::export_choices_text(c).find("format=mp3_320\nrate=96000\n") != std::string::npos);
    CHECK(ui::parse_export_choices(ui::export_choices_text(c)) == c);
}

// Issue #383, ADR 0409.
TEST_CASE("export panel: OPUS 128 / 192 / 256 after MP3 320, always 48 kHz, its size an estimate", "[ui][export]")
{
    using ui::ExportFormatChoice;
    using ui::ExportRateChoice;
    // Three lines after MP3 320, the old ones where they were.
    CHECK(ui::export_format_count == 9);
    CHECK(static_cast<std::size_t>(ExportFormatChoice::mp3_320) == 5);
    const std::array<ExportFormatChoice, 3> opus{ExportFormatChoice::opus128, ExportFormatChoice::opus192,
                                                 ExportFormatChoice::opus256};
    const std::array<std::string_view, 3> words{"OPUS 128", "OPUS 192", "OPUS 256"};
    const std::array<int, 3> kbps{128, 192, 256};
    for (std::size_t i = 0; i < opus.size(); ++i) {
        CHECK(static_cast<std::size_t>(opus[i]) == 6 + i);
        CHECK(ui::export_format_word(opus[i]) == words[i]);
        CHECK(ui::export_opus_kbps(opus[i]) == kbps[i]);
        CHECK(ui::export_is_opus(opus[i]));
        CHECK(ui::export_is_lossy(opus[i]));
        CHECK_FALSE(ui::export_is_mp3(opus[i]));
        CHECK_FALSE(ui::export_is_flac(opus[i]));
        CHECK(ui::export_format_bits(opus[i]) == 32); // the floats
        // 48 lit, the others dim, whatever was chosen.
        for (std::size_t k = 0; k < ui::export_rate_count; ++k) {
            const auto choice = static_cast<ExportRateChoice>(k);
            CHECK(ui::export_effective_rate(opus[i], choice) == ExportRateChoice::r48000);
            CHECK(ui::export_rate_reason(opus[i], choice) == (choice == ExportRateChoice::r48000 ? "" : "ONLY 48"));
        }
    }
    for (std::size_t f = 0; f < 6; ++f) {
        const auto format = static_cast<ExportFormatChoice>(f);
        CHECK_FALSE(ui::export_is_opus(format));
        CHECK(ui::export_opus_kbps(format) == 0);
        CHECK(ui::export_is_lossy(format) == (format == ExportFormatChoice::mp3_320));
    }

    // The line, with the writer's own rate.
    ExportChoices c;
    c.format = ExportFormatChoice::opus192;
    const auto line = [&](double set_rate) {
        const platform::ExportFormat f{platform::ExportType::opus, platform::ExportDepth::float32,
                                       ui::export_rate_hz(ui::export_effective_rate(c.format, c.rate)),
                                       ui::export_opus_kbps(c.format)};
        return ui::export_rate_note(c, set_rate, platform::export_rate(f, set_rate));
    };
    CHECK(line(44100.0) == "OPUS AT 48 KHZ (SET IS 44.1)");
    CHECK(line(96000.0) == "OPUS AT 48 KHZ (SET IS 96)");
    CHECK(line(48000.0).empty());
    CHECK(line(0.0).empty());
    c.rate = ExportRateChoice::r44100; // dim, 48 lit: nothing more to say
    CHECK(line(96000.0).empty());

    // No add-up promise for the stems.
    CHECK(ui::export_stems_note(true, true, true, ui::export_is_lossy(c.format)).empty());

    // The size: the bit rate over the length, the same from any set rate, with ~.
    for (std::size_t i = 0; i < opus.size(); ++i) {
        const platform::ExportFormat f{platform::ExportType::opus, platform::ExportDepth::float32, 48000.0, kbps[i]};
        const auto minute = platform::estimate_export_bytes(60.0, 2, f, 44100.0, 0);
        CHECK(minute == platform::estimate_export_bytes(60.0, 2, f, 96000.0, 0));
        CHECK(std::abs(static_cast<double>(minute) - 60.0 * kbps[i] * 125.0) < 6000.0);
    }
    const platform::ExportFormat opus128{platform::ExportType::opus, platform::ExportDepth::float32, 48000.0, 128};
    CHECK(ui::export_size_text(platform::estimate_export_bytes(60.0, 2, opus128, 48000.0, 0), true) == "~943 KB");

    // Remembered, with the rate that was chosen; an older file still reads.
    for (const auto format : opus) {
        c.format = format;
        c.rate = ExportRateChoice::r96000;
        CHECK(ui::parse_export_choices(ui::export_choices_text(c)) == c);
    }
    CHECK(ui::export_choices_text(c).find("format=opus256\nrate=96000\n") != std::string::npos);
    CHECK(ui::parse_export_choices("format=opus128\n").format == ExportFormatChoice::opus128);
    CHECK(ui::parse_export_choices("format=opus192\n").format == ExportFormatChoice::opus192);
    CHECK(ui::parse_export_choices("format=mp3_320\nrate=96000\n").format == ExportFormatChoice::mp3_320);
    CHECK(ui::parse_export_choices("format=flac24\n").format == ExportFormatChoice::flac24);
    CHECK(ui::parse_export_choices("format=opus\n").format == ExportFormatChoice::wav24); // unknown: the default

    // The panel at 1280x800 (1096 px wide): the nine formats on their own
    // line, the rate, STEMS and NORMALIZE under them, then the tail and RENDER,
    // then the folder; touch sizes, nothing off the panel or overlapping.
    const auto l = ui::layout_export_panel(1096);
    const int right = 1096 - ui::export_panel::pad;
    CHECK(l.format.back().w >= 96);
    CHECK(l.format.back().right() <= right);
    CHECK(l.rate_label.y > l.format_label.y);
    CHECK(l.rate.front().y == l.rate_label.y);
    CHECK(l.stems.y == l.rate_label.y);
    CHECK(l.stems.x > l.rate.back().right());
    CHECK(l.normalize.right() <= right);
    CHECK(l.tail_label.y > l.rate_label.y);
    CHECK(l.tail.back().right() < l.render.x);
    CHECK(l.render.y == l.tail_label.y);
    CHECK(l.render.bottom() == l.folder.bottom());
    CHECK(l.folder_label.y > l.tail_label.y);
    CHECK(l.render.bottom() + ui::export_panel::pad == ui::export_panel::height);
}

TEST_CASE("export panel: the settings file round trip; the defaults; bad lines ignored", "[ui][export]")
{
    const ExportChoices defaults;
    CHECK(defaults.format == ui::ExportFormatChoice::wav24); // ADR 0182
    CHECK(defaults.rate == ui::ExportRateChoice::set);
    CHECK_FALSE(defaults.stems);
    CHECK_FALSE(defaults.normalize);
    CHECK(defaults.tail == ExportTailChoice::off);
    CHECK(ui::parse_export_choices("") == defaults);

    // Every value of every choice comes back.
    for (std::size_t r = 0; r < ui::export_range_count; ++r) {
        for (std::size_t f = 0; f < ui::export_format_count; ++f) {
            for (std::size_t k = 0; k < ui::export_rate_count; ++k) {
                for (std::size_t t = 0; t < ui::export_tail_count; ++t) {
                    ExportChoices c;
                    c.range = static_cast<ExportRangeChoice>(r);
                    c.format = static_cast<ui::ExportFormatChoice>(f);
                    c.rate = static_cast<ui::ExportRateChoice>(k);
                    c.tail = static_cast<ExportTailChoice>(t);
                    c.stems = (r + f) % 2 == 0;
                    c.normalize = (k + t) % 2 == 1;
                    REQUIRE(ui::parse_export_choices(ui::export_choices_text(c)) == c);
                }
            }
        }
    }
    CHECK(ui::export_choices_text(defaults) ==
          "range=song\nformat=wav24\nrate=set\ntail=off\nstems=0\nnormalize=0\n");
    // Unknown keys and bad values keep the defaults; CRLF and spaces are fine.
    const auto c = ui::parse_export_choices("range = step\r\nformat=mp3\ncolour=red\nrate=96000\r\nstems=1\nnormalize\n");
    CHECK(c.range == ExportRangeChoice::step);
    CHECK(c.format == ui::ExportFormatChoice::wav24);
    CHECK(c.rate == ui::ExportRateChoice::r96000);
    CHECK(c.stems);
    CHECK_FALSE(c.normalize);

    // Through a file, as the panel keeps it.
    const auto file = test::unique_temp_path("export-settings", ".txt");
    ExportChoices d;
    d.format = ui::ExportFormatChoice::flac16;
    d.tail = ExportTailChoice::until_silence;
    REQUIRE(juce::File(file.wstring().c_str()).replaceWithText(ui::export_choices_text(d)));
    CHECK(ui::parse_export_choices(juce::File(file.wstring().c_str()).loadFileAsString().toStdString()) == d);
    std::filesystem::remove(file);
}

TEST_CASE("export panel: the progress text and fill; the messages; the render settings", "[ui][export]")
{
    ui::ExportRunProgress p;
    CHECK(ui::export_render_text(p) == "RENDER");
    CHECK(ui::export_fill(p) == 0.0f);
    p.phase = ui::ExportJobPhase::preparing;
    p.prepare_done = 3;
    p.prepare_total = 12;
    CHECK(ui::export_render_text(p) == "PREPARING 3/12");
    CHECK(ui::export_fill(p) == 0.25f);
    p.phase = ui::ExportJobPhase::rendering;
    p.frames_done = 420;
    p.frames_total = 1000;
    CHECK(ui::export_render_text(p) == "RENDER 42%");
    CHECK(ui::export_percent(p) == 42);
    CHECK(ui::export_fill(p) == 0.42f);
    // Normalize: the render is 80%, the second pass the rest.
    p.two_pass = true;
    CHECK(ui::export_percent(p) == 33);
    p.phase = ui::ExportJobPhase::writing;
    p.write_fraction = 0.5f;
    CHECK(ui::export_percent(p) == 90);
    // 100 only when finished.
    p.write_fraction = 1.0f;
    CHECK(ui::export_percent(p) == 99);
    p.phase = ui::ExportJobPhase::finished;
    CHECK(ui::export_render_text(p) == "RENDER 100%");

    CHECK(ui::export_done_text("SET 2026-11-26 1430", 204.9) == "EXPORTED SET 2026-11-26 1430 (3:24)");
    CHECK(ui::export_failed_text("CAN'T WRITE THE FILE") == "EXPORT FAILED: CAN'T WRITE THE FILE");
    CHECK(ui::export_failed_text("") == "EXPORT FAILED: UNKNOWN");

    // The engine's settings from the choices.
    ExportChoices c;
    c.tail = ExportTailChoice::s4;
    c.stems = true;
    auto s = ui::export_render_settings(c, ExportRangeChoice::from_sel, 5, engine::no_scene, 0, 44100.0);
    CHECK(s.range.kind == engine::ExportRangeKind::from_step);
    CHECK(s.range.step == 5);
    CHECK(s.tail.kind == engine::ExportTailKind::seconds);
    CHECK(s.tail.seconds == 4.0);
    CHECK(s.sample_rate == 44100.0);
    CHECK(s.stems);
    c.tail = ExportTailChoice::until_silence;
    s = ui::export_render_settings(c, ExportRangeChoice::scene, std::nullopt, 7, 12, 48000.0);
    CHECK(s.range.kind == engine::ExportRangeKind::scene);
    CHECK(s.range.scene == 7);
    CHECK(s.range.bars == 12);
    CHECK(s.tail.kind == engine::ExportTailKind::until_silence);
    s = ui::export_render_settings(c, ExportRangeChoice::step, 2, 7, 12, 48000.0);
    CHECK(s.range.kind == engine::ExportRangeKind::step);
    CHECK(s.range.step == 2);

    // The stems' names: the TRACKS row's (position and name), the rest by number.
    engine::SetRow row;
    row.present = true;
    row.tracks = {{3, "BASS", 0}, {0, "", 1}};
    const auto names = ui::export_track_names(row, 5);
    REQUIRE(names.size() == 5);
    CHECK(names[3] == ui::ExportTrackName{1, "BASS"});
    CHECK(names[0] == ui::ExportTrackName{2, "TRACK 02"});
    CHECK(names[1] == ui::ExportTrackName{2, "TRACK 02"}); // not on the row: its own number
    CHECK(names[4] == ui::ExportTrackName{5, "TRACK 05"});

    // Issue #477: the set's own tracks (those its silent count is of): the
    // row's; without a row, the engine's up to the last that holds anything.
    engine::SetState set;
    set.row = row;
    CHECK(app::export_own_tracks(set) == std::vector<bool>{true, false, false, true});
    set.row = {};
    set.channels.resize(3);
    CHECK(app::export_own_tracks(set) == std::vector<bool>{true, true, true});
    set.channels.clear();
    CHECK(app::export_own_tracks(set) == std::vector<bool>{true});
}

TEST_CASE("export job: a small set end to end, the stems without the silent tracks; cancel leaves nothing",
          "[ui][export]")
{
    juce::ScopedJuceInitialiser_GUI juce_init; // juce::Thread
    const auto set = small_set();
    const auto root = test::unique_temp_path("export-job");
    std::filesystem::create_directories(root);

    // The mix alone, on the worker.
    {
        const auto folder = root / "mix" / "exports";
        app::ExportJob job(spec_for(set, folder, false));
        job.start();
        REQUIRE(wait_for([&] { return job.finished(); }, 60.0));
        const auto& o = job.outcome();
        REQUIRE(o.status == app::ExportOutcome::Status::done);
        CHECK(o.reason.empty());
        CHECK(o.files.size() == 1);
        CHECK(names_in(folder) == std::vector<std::string>{"TEST SET 2026-11-26 1430.wav"});
        CHECK(o.seconds == 2.0); // two bars at 240 BPM
        CHECK(std::filesystem::file_size(o.mix) == 2u * 288000u + platform::wav_header_bytes);
        CHECK(job.progress().phase == ui::ExportJobPhase::finished);
        CHECK(ui::export_percent(job.progress()) == 100);
    }

    // Stems: KICK and SINE and MASTER (no returns since issue #221); the 14 empty slots left out.
    {
        const auto folder = root / "stems" / "exports";
        app::ExportJob job(spec_for(set, folder, true));
        job.start();
        REQUIRE(wait_for([&] { return job.finished(); }, 60.0));
        const auto& o = job.outcome();
        REQUIRE(o.status == app::ExportOutcome::Status::done);
        CHECK(o.silent == 0); // issue #477: the 14 empty slots are not the set's
        CHECK(o.files.size() == 4); // the mix, 2 tracks, MASTER
        CHECK(names_in(folder) == std::vector<std::string>{"TEST SET 2026-11-26 1430", "TEST SET 2026-11-26 1430.wav"});
        CHECK(names_in(o.stems_folder) ==
              std::vector<std::string>{"01 KICK.wav", "02 SINE.wav", "MASTER.wav"});
        for (const auto& f : o.files) {
            CHECK(std::filesystem::exists(f));
        }
    }

    // MP3 (issue #361): the same, as .mp3 files of 320 kbps.
    {
        const auto folder = root / "mp3" / "exports";
        auto spec = spec_for(set, folder, true);
        spec.write.format.type = platform::ExportType::mp3;
        spec.write.normalize = true;
        app::ExportJob job(std::move(spec));
        job.start();
        REQUIRE(wait_for([&] { return job.finished(); }, 60.0));
        const auto& o = job.outcome();
        REQUIRE(o.status == app::ExportOutcome::Status::done);
        CHECK(o.silent == 0); // issue #477: the 14 empty slots are not the set's
        CHECK(o.seconds == 2.0);
        CHECK(names_in(folder) == std::vector<std::string>{"TEST SET 2026-11-26 1430", "TEST SET 2026-11-26 1430.mp3"});
        CHECK(names_in(o.stems_folder) == std::vector<std::string>{"01 KICK.mp3", "02 SINE.mp3", "MASTER.mp3"});
        for (const auto& f : o.files) {
            const auto bytes = std::filesystem::file_size(f);
            CHECK(bytes > 80000); // 40,000 bytes a second
            CHECK(bytes < 84000);
        }
    }

    // Opus (issue #383): the same, as .opus files at 48 kHz.
    {
        const auto folder = root / "opus" / "exports";
        auto spec = spec_for(set, folder, true);
        spec.write.format = {platform::ExportType::opus, platform::ExportDepth::float32, 0.0, 128};
        spec.write.normalize = true;
        app::ExportJob job(std::move(spec));
        job.start();
        REQUIRE(wait_for([&] { return job.finished(); }, 60.0));
        const auto& o = job.outcome();
        REQUIRE(o.status == app::ExportOutcome::Status::done);
        CHECK(o.silent == 0); // issue #477: the 14 empty slots are not the set's
        CHECK(o.seconds == 2.0);
        CHECK(names_in(folder) == std::vector<std::string>{"TEST SET 2026-11-26 1430", "TEST SET 2026-11-26 1430.opus"});
        CHECK(names_in(o.stems_folder) == std::vector<std::string>{"01 KICK.opus", "02 SINE.opus", "MASTER.opus"});
        for (const auto& f : o.files) {
            const auto bytes = std::filesystem::file_size(f);
            CHECK(bytes > 2000); // VBR: a bare sine takes more than 16,000 bytes a second
            CHECK(bytes < 100000);
        }
    }

    // Cancel while it renders: nothing is left (not even the exports folder it made).
    {
        const auto long_set = small_set(64, 16); // 1024 bars: far longer than the wait
        const auto folder = root / "cancel" / "exports";
        app::ExportJob job(spec_for(long_set, folder, true));
        job.start();
        REQUIRE(wait_for([&] { return job.progress().frames_done > 48000; }, 60.0));
        CHECK(job.progress().phase == ui::ExportJobPhase::rendering);
        CHECK(std::filesystem::exists(folder)); // the temporary files are there
        job.cancel();
        REQUIRE(wait_for([&] { return job.finished(); }, 30.0));
        CHECK(job.outcome().status == app::ExportOutcome::Status::cancelled);
        CHECK(job.outcome().files.empty());
        CHECK_FALSE(std::filesystem::exists(folder));
    }

    // A job destroyed while running cancels and cleans up too.
    {
        const auto long_set = small_set(64, 16);
        const auto folder = root / "destroyed" / "exports";
        {
            app::ExportJob job(spec_for(long_set, folder, false));
            job.start();
            REQUIRE(wait_for([&] { return job.progress().frames_done > 0; }, 60.0));
        }
        CHECK_FALSE(std::filesystem::exists(folder));
    }

    // A failure: an empty chain for SONG, nothing written.
    {
        auto empty = set;
        empty.state.chain = {};
        const auto folder = root / "failed" / "exports";
        app::ExportJob job(spec_for(empty, folder, false));
        const auto o = job.run_here();
        CHECK(o.status == app::ExportOutcome::Status::failed);
        CHECK_FALSE(o.reason.empty());
        CHECK_FALSE(std::filesystem::exists(folder));
    }
    std::filesystem::remove_all(root);
}

// The live check (issue #160): the live engine renders 256-frame blocks
// paced as a device would call it (every 5.33 ms, a high-priority thread)
// while exports run back to back on the worker (low priority). Every block
// must be rendered before the next one is due. Timed, so it is in the slow
// suite (one test at a time); the fast suite runs 12 processes at once.
TEST_CASE("export job: the live engine keeps its deadline while an export runs", "[ui][export][slow]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    const auto set = small_set(4, 64); // 256 bars
    const auto root = test::unique_temp_path("export-live");

    engine::Engine live(manual_config());


    live.prepare(rate, block);
    REQUIRE(live.restore_set(set.state));
    REQUIRE(live.launch_scene(set.scene));
    REQUIRE(live.push_command(engine::Command::make_transport(engine::TransportAction::start, 0, false)));
    for (std::size_t t = 0; t < 2; ++t) {
        (void)live.pitch_cache(t, engine::SoundSlot::a).render_all();
    }

    struct Callback final : juce::Thread {
        Callback(engine::Engine& e) : juce::Thread("live callback"), engine(e) {}
        void run() override
        {
            std::vector<float> l(block), r(block);
            float* outs[2] = {l.data(), r.data()};
            using clock = std::chrono::steady_clock;
            const auto period = std::chrono::duration<double>(block / rate);
            const auto t0 = clock::now();
            for (int k = 0; k < blocks; ++k) {
                const auto due = t0 + std::chrono::duration_cast<clock::duration>(period * k);
                while (clock::now() < due) {
                    std::this_thread::yield(); // the device's next callback
                }
                const auto start = clock::now();
                engine.render(outs, 2, block);
                const auto end = clock::now();
                const double ms = std::chrono::duration<double, std::milli>(end - start).count();
                worst_ms = std::max(worst_ms, ms);
                sum_ms += ms;
                // Done before the next callback is due.
                if (end > due + std::chrono::duration_cast<clock::duration>(period)) {
                    ++late;
                }
            }
        }
        engine::Engine& engine;
        int blocks = static_cast<int>(8.0 * rate / block); // 8 s
        int late = 0;
        double worst_ms = 0.0;
        double sum_ms = 0.0;
    };

    // Alone first (the reference), then with exports running.
    const auto run_live = [&](bool exporting, Callback& cb) {
        std::unique_ptr<app::ExportJob> job;
        int exports = 0;
        if (exporting) {
            job = std::make_unique<app::ExportJob>(spec_for(set, root / std::to_string(exports), true));
            job->start();
        }
        cb.startThread(juce::Thread::Priority::highest);
        while (cb.isThreadRunning()) {
            if (job != nullptr && job->finished()) {
                REQUIRE(job->outcome().status == app::ExportOutcome::Status::done);
                ++exports;
                job = std::make_unique<app::ExportJob>(spec_for(set, root / std::to_string(exports), true));
                job->start();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        const double rendered = job != nullptr ? static_cast<double>(job->progress().frames_done) / rate : 0.0;
        job.reset(); // cancelled
        return std::pair<int, double>{exports, rendered};
    };
    Callback alone(live);
    (void)run_live(false, alone);
    Callback with(live);
    const auto [exports, partial] = run_live(true, with);
    std::printf("live callback, 256 frames at 48 kHz (5.33 ms): alone worst %.3f ms, mean %.4f ms, late %d; "
                "with exports worst %.3f ms, mean %.4f ms, late %d; %d exports of 256 s with stems finished, "
                "%.1f s of the next\n",
                alone.worst_ms, alone.sum_ms / alone.blocks, alone.late, with.worst_ms, with.sum_ms / with.blocks,
                with.late, exports, partial);
    CHECK(with.late == 0);
    CHECK(with.worst_ms < 1000.0 * block / rate);
    CHECK(exports + partial > 0.0); // the export did run meanwhile
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}
