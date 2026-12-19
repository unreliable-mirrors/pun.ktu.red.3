// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// HUM TO CLIP's preview (issue #356, ADR 0375), the plain part: the choices
// and their settings file; a track's sound as a source (takes, BARS, loops,
// speeds; oscillators and keymaps refused in words); the analysis once on
// its worker and the clip again for every choice; KEEP as one undo step
// under a free name; AGAIN, no notes, closing while it runs; the layout, the
// roll, the learn actions; the FROM row, with nothing to read too (issue
// #360, ADR 0385), and SHAPE without its TO CLIP. The melody is made up.

#include <pun/engine/engine.hpp>
#include <pun/ui/frame_layout.hpp>
#include <pun/ui/hum_preview.hpp>
#include <pun/ui/mapping_list.hpp>
#include <pun/ui/shape.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/ui/top_bar.hpp>
#include <pun/ui/view_model.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

using Catch::Approx;
using pun::engine::ClipTick;
using pun::engine::HumScale;
using pun::engine::Sample;
using pun::engine::SamplerZone;
using pun::engine::SoundSlot;
using pun::ui::HumChoices;
using pun::ui::HumPhase;
using pun::ui::HumPreview;
using pun::ui::HumSource;
using pun::ui::ShapeCtl;

namespace {

constexpr double rate = 48000.0;
constexpr ClipTick beat = 960;

struct Hummed {
    double start, length, pitch; // seconds, seconds, MIDI
};

// A voice of six harmonics over the notes.
std::shared_ptr<const Sample> hum(double seconds, const std::vector<Hummed>& notes)
{
    std::vector<float> x(static_cast<std::size_t>(seconds * rate));
    double phase = 0.0;
    for (std::size_t i = 0; i < x.size(); ++i) {
        const double t = static_cast<double>(i) / rate;
        for (const auto& n : notes) {
            const double in = t - n.start;
            const double left = n.length - in;
            if (in < 0.0 || left <= 0.0) {
                continue;
            }
            phase += 440.0 * std::exp2((n.pitch - 69.0) / 12.0) / rate;
            phase -= std::floor(phase);
            double v = 0.0;
            for (int k = 1; k <= 6; ++k) {
                v += std::sin(2.0 * std::numbers::pi * k * phase) / k;
            }
            x[i] = static_cast<float>(0.2 * v * std::clamp(std::min(in / 0.015, left / 0.03), 0.0, 1.0));
        }
    }
    return Sample::make_mono(rate, x);
}

// 2 bars at 120 (4 s): D3 F3 G#3 E3, a little off the grid.
const std::vector<Hummed> melody{{0.02, 0.42, 62.2}, {0.53, 0.40, 65.1}, {1.02, 0.85, 68.0}, {2.03, 0.90, 64.1}};

std::vector<int> pitches(const pun::engine::ClipContents& c)
{
    std::vector<int> p;
    for (const auto& n : c.notes) {
        p.push_back(n.pitch);
    }
    return p;
}

std::vector<ClipTick> starts(const pun::engine::ClipContents& c)
{
    std::vector<ClipTick> s;
    for (const auto& n : c.notes) {
        s.push_back(n.start);
    }
    return s;
}

SamplerZone zone_of(std::shared_ptr<const Sample> sound)
{
    SamplerZone z;
    z.source = std::move(sound);
    z.sample = z.source;
    return z;
}

void find(HumPreview& p, double tempo = 120.0, std::uint32_t meter = 4)
{
    REQUIRE(p.finder().wait(std::chrono::seconds(30)));
    REQUIRE(p.update(tempo, meter));
}

void open_melody(HumPreview& p)
{
    const auto from = pun::ui::hum_source_of(zone_of(hum(4.0, melody)), SoundSlot::a, "VOX");
    REQUIRE(from.source);
    p.open(*from.source, 120.0, 4);
    CHECK(p.phase() == HumPhase::finding);
    CHECK_FALSE(p.can_keep());
    CHECK(pun::ui::hum_status_text(p) == "FINDING THE NOTES...");
    find(p);
}

} // namespace

TEST_CASE("hum preview: the choices in their ranges, and as the settings file has them", "[ui][hum]")
{
    const HumChoices c{HumScale::dorian, 9, -2, 0.35};
    CHECK(pun::ui::hum_choices_text(c) == "scale=dorian\nroot=9\noct=-2\nstrength=35\nfrom=sing\nbars=4\n");
    CHECK(pun::ui::parse_hum_choices(pun::ui::hum_choices_text(c)) == c);
    for (std::size_t i = 0; i < pun::engine::hum_scale_count; ++i) {
        const HumChoices s{static_cast<HumScale>(i), 0, 0, 1.0};
        CHECK(pun::ui::parse_hum_choices(pun::ui::hum_choices_text(s)) == s);
    }
    // Issue #357: the FROM used last and SING's bars.
    HumChoices track = c;
    track.from = pun::ui::HumFrom::track_sound;
    track.bars = 8;
    CHECK(pun::ui::parse_hum_choices(pun::ui::hum_choices_text(track)) == track);
    CHECK(pun::ui::parse_hum_choices("from=piano\nbars=3").from == pun::ui::HumFrom::sing);
    CHECK(pun::ui::parse_hum_choices("from=piano\nbars=3").bars == 4);
    CHECK(pun::ui::parse_hum_choices("") == HumChoices{});
    CHECK(pun::ui::parse_hum_choices("scale=lydian\r\nroot=12\r\nstrength=x\r\nnoise\r\noct=9") ==
          HumChoices{HumScale::off, 0, 3, 1.0});
    CHECK(pun::ui::tidy_hum_choices({HumScale::off, 40, -9, std::nan("")}) == HumChoices{HumScale::off, 11, -3, 1.0});
    CHECK(pun::ui::hum_oct_text(2) == "+2");
    CHECK(pun::ui::hum_oct_text(0) == "0");
    CHECK(pun::ui::hum_oct_text(-1) == "-1");
}

TEST_CASE("hum preview: the notes once, the clip again for every choice and for the set's tempo", "[ui][hum]")
{
    HumPreview p;
    open_melody(p);
    REQUIRE(p.phase() == HumPhase::notes);
    CHECK(p.analyses() == 1);
    CHECK(p.clip().beats == 8);
    CHECK(p.clip().name == "VOX");
    CHECK(pitches(p.clip()) == std::vector<int>{62, 65, 68, 64});
    CHECK(starts(p.clip()) == std::vector<ClipTick>{0, beat, 2 * beat, 4 * beat});
    CHECK(pun::ui::hum_status_text(p) == "4 NOTES \xc2\xb7 2 BARS");

    auto c = p.choices();
    c.scale = HumScale::major; // C MAJOR: G# to A (or G)
    REQUIRE(p.set_choices(c));
    CHECK((p.clip().notes[2].pitch == 67 || p.clip().notes[2].pitch == 69));
    c.root = 3; // D# MAJOR: D, F, G#, D# or F for E
    REQUIRE(p.set_choices(c));
    CHECK(p.clip().notes[2].pitch == 68);
    CHECK(p.clip().notes[3].pitch != 64);
    c = {};
    c.octaves = -1;
    REQUIRE(p.set_choices(c));
    CHECK(pitches(p.clip()) == std::vector<int>{50, 53, 56, 52});
    c.strength = 0.0;
    REQUIRE(p.set_choices(c));
    CHECK(p.clip().notes[1].start > beat);
    CHECK(p.clip().notes[1].start < beat + 150);
    CHECK_FALSE(p.set_choices(c)); // the same
    CHECK_FALSE(p.update(120.0, 4));

    // 3/4: the same take is 8 beats, so 3 bars of it. The take's own tempo
    // stays; the set's is not asked.
    CHECK(p.update(120.0, 3));
    CHECK(p.clip().beats == 9);
    (void)p.update(97.0, 4);
    CHECK(p.settings().tempo_bpm == 120.0);
    CHECK(p.analyses() == 1);
    CHECK(p.take().notes.size() == 4);

    // The choices stay for the next recording.
    open_melody(p);
    CHECK(p.choices() == c);
    CHECK(p.clip().notes[0].pitch == 50);
    CHECK(p.analyses() == 2);
}

TEST_CASE("hum preview: where bar 1 falls and how long the clip is", "[ui][hum]")
{
    const auto sound = hum(4.0, melody); // a whole-bar take at 120
    auto z = zone_of(sound);
    const auto source = [&] {
        const auto from = pun::ui::hum_source_of(z, SoundSlot::a, "T");
        REQUIRE(from.source);
        return *from.source;
    };
    CHECK(source().tempo_bpm == 120.0);
    CHECK(source().bar_one_seconds == 0.0);
    CHECK(source().beats == Approx(8.0));

    // S moved into bar 1: the take's bar line stays where it was.
    z.shape.start = 24000;
    CHECK(source().bar_one_seconds == Approx(-0.5));
    CHECK(source().beats == Approx(8.0));
    {
        HumPreview p;
        p.open(source(), 90.0, 4);
        find(p, 90.0);
        CHECK(starts(p.clip()) == std::vector<ClipTick>{beat, 2 * beat, 4 * beat}); // the first is cut off
    }
    // The loop on: from the loop's start.
    z.shape.start = 0;
    z.loop.on = true;
    z.loop.start = 48000;
    z.loop.end = 144000;
    CHECK(source().start == 48000);
    CHECK(source().end == 144000);
    CHECK(source().bar_one_seconds == 0.0);
    CHECK(source().beats == Approx(4.0));
    z.loop.on = false;

    // Not whole bars at the tempo it came with: from S, at the set's tempo,
    // in the bars the notes fill.
    z = zone_of(hum(4.7, melody));
    CHECK(source().tempo_bpm == 0.0);
    CHECK(source().beats == 0.0);
    {
        HumPreview p;
        p.open(source(), 60.0, 4);
        find(p, 60.0);
        CHECK(p.clip().beats == 4);
        CHECK(p.update(120.0, 4)); // it follows the set's tempo
        CHECK(p.clip().beats == 8);
        CHECK(starts(p.clip())[1] == beat);
        CHECK(p.analyses() == 1);
    }
    // BARS, its pitch kept: the melody over 1 bar, as high as it was sung.
    z.shape.mode = pun::engine::TimeMode::bars;
    z.shape.bars = 1.0;
    z.shape.end = 192000;
    CHECK(source().beats == Approx(4.0));
    {
        HumPreview p;
        p.open(source(), 120.0, 4);
        find(p);
        CHECK(p.clip().beats == 4);
        CHECK(starts(p.clip()) == std::vector<ClipTick>{0, beat / 2, beat, 2 * beat});
        CHECK(pitches(p.clip())[0] == 62);
    }
    // Tape-style: twice as fast, an octave up, as it is heard.
    z.shape.keep_pitch = false;
    {
        HumPreview p;
        p.open(source(), 120.0, 4);
        find(p);
        CHECK(pitches(p.clip()) == std::vector<int>{74, 77, 80, 76});
        CHECK(starts(p.clip()) == std::vector<ClipTick>{0, beat / 2, beat, 2 * beat});
    }
}

TEST_CASE("hum preview: a sound that can't be converted says why", "[ui][hum]")
{
    const auto reason = [](const SamplerZone& z) {
        const auto from = pun::ui::hum_source_of(z, SoundSlot::a, "T");
        CHECK_FALSE(from.source);
        return from.reason;
    };
    CHECK(reason(SamplerZone{}) == "THERE IS NO SOUND HERE YET");
    CHECK(reason(pun::ui::with_osc(zone_of(hum(1.0, melody)), SoundSlot::a)) ==
          "AN OSCILLATOR HAS NO RECORDING TO FIND NOTES IN");
    const auto keymap = pun::ui::demo_shape_zone(*pun::ui::parse_shape_demo("keymap"), rate);
    CHECK(reason(keymap) == "A KEYMAP IS MANY SAMPLES: LOAD ONE RECORDING");
    SamplerZone speech;
    pun::engine::SpeechSettings words;
    words.on = true;
    speech.speech = pun::engine::SpeechSound::make(words, {});
    REQUIRE(speech.speech != nullptr);
    CHECK(reason(speech) == "SPEECH IS MADE FROM ITS TEXT: IT HAS NO RECORDING TO FIND NOTES IN");
}

TEST_CASE("hum preview: KEEP is a new clip on the selected track, one undo step, under a free name", "[ui][hum]")
{
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    (void)model.update(0.0);
    HumPreview p;
    CHECK(pun::ui::keep_hum_clip(model, p) == pun::engine::no_clip); // closed
    open_melody(p);
    const auto id = pun::ui::keep_hum_clip(model, p);
    REQUIRE(id != pun::engine::no_clip);
    CHECK_FALSE(p.is_open());
    (void)model.update(20.0);
    CHECK(model.clip_bar().clip == id); // the selected track's
    CHECK(model.history().size() == 1); // the clip and its notes: one step of the set's (issue #459)
    CHECK(model.history().undo_label() == "HUM TO CLIP 01");
    REQUIRE(model.clip(id));
    CHECK(model.clip(id)->name() == "VOX");
    CHECK(pitches(model.clip(id)->contents()) == std::vector<int>{62, 65, 68, 64});
    CHECK(model.clip(id)->beats() == 8);
    // UNDO takes the clip back (once nothing plays it), REDO brings it back
    // under its id.
    CHECK(model.history().undo() == pun::ui::SetHistory::Outcome::done);
    (void)model.update(40.0);
    CHECK(model.history().redo() == pun::ui::SetHistory::Outcome::done);
    REQUIRE(model.clip(id));
    CHECK(model.clip(id)->notes().size() == 4);

    open_melody(p);
    const auto second = pun::ui::keep_hum_clip(model, p);
    REQUIRE(model.clip(second));
    CHECK(model.clip(second)->name() == "VOX 2");
    CHECK(pun::ui::free_clip_name("VOX 2", {"VOX", "VOX 2"}) == "VOX 3");
    CHECK(pun::ui::free_clip_name("HUM 1", {"HUM 2"}) == "HUM 1");
    CHECK(pun::ui::hum_kept_text(model.clip(second)->contents(), 4) == "HUM TO CLIP: 4 NOTES \xc2\xb7 2 BARS");

    // AGAIN: nothing written.
    open_melody(p);
    const auto clips = engine.clip_store().size();
    const auto revision = engine.set_revision();
    p.close();
    CHECK_FALSE(p.is_open());
    CHECK(pun::ui::keep_hum_clip(model, p) == pun::engine::no_clip);
    CHECK(engine.clip_store().size() == clips);
    CHECK(engine.set_revision() == revision);
}

TEST_CASE("hum preview: no notes says so, with a hint, and can't be kept", "[ui][hum]")
{
    pun::engine::Engine engine;
    engine.prepare(rate, 512);
    pun::ui::ViewModel model(engine, [&](const pun::engine::Command& c) { return engine.push_command(c); });
    HumPreview p;
    p.open(*pun::ui::hum_source_of(zone_of(hum(2.0, {})), SoundSlot::a, "BREATH").source, 120.0, 4);
    find(p);
    CHECK(p.phase() == HumPhase::no_notes);
    CHECK_FALSE(p.can_keep());
    CHECK(pun::ui::hum_status_text(p) == "NO NOTES FOUND");
    CHECK(pun::ui::hum_hint(p)[0].find("ONE NOTE AT A TIME") != std::string::npos);
    CHECK_FALSE(pun::ui::hum_hint(p)[1].empty());
    CHECK(pun::ui::keep_hum_clip(model, p) == pun::engine::no_clip);
    CHECK(engine.clip_store().size() == 0);
    (void)p.set_choices({HumScale::minor, 2, 1, 0.5}); // harmless
    CHECK(p.phase() == HumPhase::no_notes);

    // Sung, but all before bar 1.
    auto s = *pun::ui::hum_source_of(zone_of(hum(4.0, melody)), SoundSlot::a, "EARLY").source;
    s.bar_one_seconds = 3.5;
    p.open(s, 120.0, 4);
    find(p);
    CHECK(p.phase() == HumPhase::no_notes);
    CHECK(pun::ui::hum_hint(p)[0].find("OUTSIDE") != std::string::npos);
}

TEST_CASE("hum preview: closed while the analysis runs, nothing comes of it; the next one follows", "[ui][hum]")
{
    const auto from = pun::ui::hum_source_of(zone_of(hum(4.0, melody)), SoundSlot::a, "ONE");
    HumPreview p;
    p.open(*from.source, 120.0, 4);
    p.close(); // doesn't wait
    CHECK_FALSE(p.finder().busy());
    REQUIRE(p.finder().wait(std::chrono::seconds(30)));
    CHECK_FALSE(p.update(120.0, 4));
    CHECK_FALSE(p.finder().running());
    CHECK(p.phase() == HumPhase::closed);
    CHECK(p.analyses() == 0);

    // Closed, and another opened before the first one ended: the second's notes.
    p.open(*from.source, 120.0, 4);
    p.close();
    auto other = *pun::ui::hum_source_of(zone_of(hum(2.0, {{0.5, 0.4, 59.0}})), SoundSlot::a, "TWO").source;
    p.open(other, 120.0, 4);
    for (int i = 0; i < 2 && p.phase() == HumPhase::finding; ++i) {
        REQUIRE(p.finder().wait(std::chrono::seconds(30)));
        (void)p.update(120.0, 4);
    }
    REQUIRE(p.phase() == HumPhase::notes);
    CHECK(p.clip().name == "TWO");
    CHECK(pitches(p.clip()) == std::vector<int>{59});
    CHECK(p.analyses() == 1);

    // Gone while it runs: the destructor lets the thread end.
    auto gone = std::make_unique<HumPreview>();
    gone->open(*from.source, 120.0, 4);
    gone.reset();
    SUCCEED();
}

TEST_CASE("hum preview: the layout clears the transport and PANIC, its targets 44 px or more", "[ui][hum]")
{
    using pun::ui::BottomHeight;
    using pun::ui::Rect;
    for (const auto& [w, h] : {std::pair{1280, 800}, std::pair{1920, 1080}, std::pair{1280, 720}, std::pair{1024, 768}}) {
        for (const auto view : {pun::ui::View::instrument, pun::ui::View::scenes}) {
            for (const auto bottom : {BottomHeight::folded, BottomHeight::normal, BottomHeight::grown}) {
                INFO(w << "x" << h << " view " << static_cast<int>(view) << " bottom " << static_cast<int>(bottom));
                pun::ui::FrameOptions o;
                o.width = w;
                o.height = h;
                o.view = view;
                o.bottom = bottom;
                const auto f = pun::ui::layout_frame(o);
                const auto b = pun::ui::hum_panel_bounds(f, h);
                CHECK(b.y >= f.top_bar.bottom());
                CHECK(b.y >= f.tracks_row.bottom()); // the destination in view
                CHECK(b.x >= 0);
                CHECK(b.right() <= w);
                CHECK(b.bottom() <= h);
                CHECK(b.h >= pun::ui::hum_panel::min_h);
                const auto l = pun::ui::layout_hum_panel(b.w, b.h);
                std::vector<Rect> targets(l.scales.begin(), l.scales.end());
                targets.insert(targets.end(), l.roots.begin(), l.roots.end());
                targets.insert(targets.end(), {l.oct_down, l.oct_up, l.strength, l.again, l.keep, l.track_sound});
                std::vector<Rect> all = targets;
                all.insert(all.end(), {l.title, l.status, l.keys, l.roll, l.oct_value, l.from_label, l.from_note});
                for (std::size_t i = 0; i < all.size(); ++i) {
                    INFO("part " << i);
                    CHECK(all[i].x >= 0);
                    CHECK(all[i].y >= 0);
                    CHECK(all[i].right() <= b.w);
                    CHECK(all[i].bottom() <= b.h);
                    for (std::size_t k = i + 1; k < all.size(); ++k) {
                        const bool apart = all[i].right() <= all[k].x || all[k].right() <= all[i].x ||
                                           all[i].bottom() <= all[k].y || all[k].bottom() <= all[i].y;
                        CHECK(apart);
                    }
                }
                for (const auto& t : targets) {
                    CHECK(t.w >= 44);
                    CHECK(t.h >= 44);
                }
                CHECK(l.roll.h >= 130);
                CHECK(l.strength.w >= 120);
            }
        }
    }
}

TEST_CASE("hum preview: the roll has the clip's notes, what was sung behind them, and the scale's rows", "[ui][hum]")
{
    HumPreview p;
    const pun::ui::Rect area{50, 40, 800, 260};
    CHECK(pun::ui::hum_roll(p, area).rows.empty());
    open_melody(p);
    auto r = pun::ui::hum_roll(p, area);
    REQUIRE(r.notes.size() == 4);
    REQUIRE(r.sung.size() == 4);
    CHECK(r.rows.size() >= 13);
    CHECK(r.rows.front().r.y == area.y);
    CHECK(r.rows.back().r.bottom() == area.bottom());
    CHECK(r.lines.size() == 9); // 8 beats and the end
    CHECK(r.lines[0].bar);
    CHECK_FALSE(r.lines[1].bar);
    CHECK(r.lines[4].bar);
    CHECK(r.notes[0].r.x == area.x);
    CHECK(r.notes[3].r.x == area.x + area.w / 2); // bar 2
    for (std::size_t i = 0; i < r.notes.size(); ++i) {
        const auto row = std::find_if(r.rows.begin(), r.rows.end(), [&](const auto& x) { return x.note == r.notes[i].note; });
        REQUIRE(row != r.rows.end());
        CHECK(r.notes[i].r.y == row->r.y);
        CHECK(std::abs(r.sung[i].r.x - r.notes[i].r.x) <= 10);
        CHECK(std::abs(r.sung[i].r.y - r.notes[i].r.y) <= row->r.h);
        CHECK(r.notes[i].r.right() <= area.right());
    }
    CHECK(r.sung[0].r.y < r.notes[0].r.y); // 20 cents sharp: a little above
    CHECK(std::all_of(r.rows.begin(), r.rows.end(), [](const auto& x) { return x.in_scale && !x.root; }));

    (void)p.set_choices({HumScale::pentatonic_minor, 2, 1, 1.0});
    r = pun::ui::hum_roll(p, area);
    for (const auto& row : r.rows) {
        CHECK(row.in_scale == pun::engine::in_hum_scale(HumScale::pentatonic_minor, 2, row.note));
        CHECK(row.root == (row.note % 12 == 2));
    }
    CHECK(r.sung[0].note == 74); // OCT moves both
    CHECK(r.notes[0].note == 74);
}

TEST_CASE("hum preview: learn actions, their words, and what a CC sets", "[ui][hum][learn]")
{
    using pun::ui::HumCtl;
    for (std::size_t i = 0; i < pun::ui::hum_ctl_count; ++i) {
        const auto c = static_cast<HumCtl>(i);
        const auto name = pun::ui::hum_action_name(c);
        CHECK(pun::ui::parse_hum_action(name) == c);
        CHECK(pun::ui::app_action_words(name).known);
        CHECK(pun::ui::is_hum_value_action(name) ==
              (c == HumCtl::scale || c == HumCtl::root || c == HumCtl::oct || c == HumCtl::strength));
    }
    CHECK_FALSE(pun::ui::parse_hum_action("hum"));
    CHECK(pun::ui::app_action_words("hum_strength").text == "HUM STRENGTH");
    const HumChoices c;
    CHECK(pun::ui::with_hum_value(c, HumCtl::scale, 1.0f).scale == HumScale::mixolydian);
    CHECK(pun::ui::with_hum_value(c, HumCtl::root, 0.5f).root == 6);
    CHECK(pun::ui::with_hum_value(c, HumCtl::oct, 0.0f).octaves == -3);
    CHECK(pun::ui::with_hum_value(c, HumCtl::oct, 0.5f).octaves == 0);
    CHECK(pun::ui::with_hum_value(c, HumCtl::oct, 1.0f).octaves == 3);
    CHECK(pun::ui::with_hum_value(c, HumCtl::strength, 0.25f).strength == Approx(0.25));
    CHECK(pun::ui::app_action_words("hum_sing").text == "HUM SING");
    CHECK(pun::ui::app_action_words("hum_bars_8").text == "HUM BARS 8");
    CHECK(pun::ui::hum_ctl_bars(HumCtl::bars_2) == 2);
    CHECK(pun::ui::hum_ctl_bars(HumCtl::sing) == 0);
    const auto with = pun::ui::layout_hum_panel(960, 444, true);
    CHECK(pun::ui::hum_ctl_at(with, with.sing.x + 5, with.sing.y + 5) == HumCtl::sing);
    CHECK(pun::ui::hum_ctl_at(with, with.sing_bars[3].x + 5, with.sing_bars[3].y + 5) == HumCtl::bars_8);
    const auto l = pun::ui::layout_hum_panel(960, 444);
    CHECK(pun::ui::hum_ctl_at(l, l.keep.x + 5, l.keep.y + 5) == HumCtl::keep);
    CHECK(pun::ui::hum_ctl_at(l, l.roots[7].x + 5, l.roots[7].y + 5) == HumCtl::root);
    CHECK(pun::ui::hum_ctl_at(l, l.track_sound.x + 5, l.track_sound.y + 5) == HumCtl::track_sound);
    CHECK_FALSE(pun::ui::hum_ctl_at(l, l.roll.x + 5, l.roll.y + 5));
}

TEST_CASE("hum panel: SHAPE has no HUM TO CLIP; its TIME readouts are in their place, SLICES keeps its TO CLIP",
          "[ui][hum][shape]")
{
    const auto i = [](ShapeCtl c) { return static_cast<std::size_t>(c); };
    pun::ui::ShapeSoundView slices;
    slices.slices = true;
    for (const auto& [w, h] : {std::pair{960, 372}, std::pair{1440, 652}}) {
        const auto area = pun::ui::Rect{0, 0, w, h};
        const int page = w == 960 ? 1 : 0; // issue #444: SOURCE's page at 1280
        const auto keys = pun::ui::layout_shape_controls(area, page);
        const auto sl = pun::ui::layout_shape_controls(area, page, pun::ui::EnvView::amp, slices);
        CHECK(keys.shown[i(ShapeCtl::time_readout)]);
        CHECK_FALSE(keys.shown[i(ShapeCtl::slice_to_clip)]);
        CHECK(sl.shown[i(ShapeCtl::slice_to_clip)]);
        // Issue #444: SLICES' TO CLIP in SOURCE's third row, its readouts kept.
        CHECK(sl.rects[i(ShapeCtl::slice_to_clip)].y == sl.shape.rows[2]);
        CHECK(sl.rects[i(ShapeCtl::time_readout)] == keys.rects[i(ShapeCtl::time_readout)]);
    }
    for (std::size_t c = 0; c < pun::ui::shape_ctl_count; ++c) {
        CHECK(pun::ui::shape_action_name(static_cast<ShapeCtl>(c)) != "shape_hum_to_clip");
    }
    CHECK_FALSE(pun::ui::parse_shape_action("shape_hum_to_clip"));

    // A saved mapping loses its binding, and only that.
    namespace e = pun::engine;
    e::Mapping m;
    m.bindings.push_back({"midi:ch1:note:36", e::app_action("shape_hum_to_clip")});
    m.bindings.push_back({"midi:ch1:note:37", e::app_action("shape_slice_to_clip")});
    m.bindings.push_back({"midi:ch1:note:38", e::app_action("clip_hum")});
    REQUIRE(pun::ui::drop_hum_to_clip_actions(m) == 1);
    REQUIRE(m.bindings.size() == 2);
    CHECK(m.bindings[0].action.app == "shape_slice_to_clip");
    CHECK(m.bindings[1].action.app == "clip_hum");
    CHECK(pun::ui::drop_hum_to_clip_actions(m) == 0);
    CHECK(pun::ui::app_action_words("clip_hum").text == "CLIP HUM");
    CHECK(pun::ui::app_action_words("clip_hum").known);
}

TEST_CASE("hum panel: TRACK SOUND with nothing to read says why, and follows the track selected", "[ui][hum]")
{
    const auto track = [](std::size_t t, const SamplerZone& z) {
        const std::string label = "T0" + std::to_string(t + 1);
        return pun::ui::HumTrackSound{t, label, pun::ui::hum_source_of(z, SoundSlot::a, label + " TAKE")};
    };
    const auto sung = track(0, zone_of(hum(2.0, melody)));
    const auto breath = track(1, zone_of(hum(2.0, {})));
    const auto empty = track(2, SamplerZone{});
    const auto osc = track(3, pun::ui::with_osc(SamplerZone{}, SoundSlot::a));

    HumPreview p;
    CHECK_FALSE(p.follows(sung)); // closed
    CHECK(pun::ui::hum_from_note(p, sung).empty());
    p.open_track(empty, 120.0, 4);
    CHECK(p.phase() == HumPhase::nothing);
    CHECK(p.is_open());
    CHECK_FALSE(p.can_keep());
    CHECK(pun::ui::hum_status_text(p) == "NOTHING TO READ");
    CHECK(pun::ui::hum_hint(p)[0] == "THERE IS NO SOUND HERE YET");
    CHECK_FALSE(pun::ui::hum_hint(p)[1].empty());
    CHECK_FALSE(p.update(90.0, 3)); // the set's tempo and meter change nothing
    (void)p.set_choices({HumScale::minor, 2, 1, 0.5});
    CHECK(p.phase() == HumPhase::nothing);
    CHECK_FALSE(p.follows(empty));
    CHECK(p.follows(osc));
    CHECK(p.follows(sung));
    auto loaded = sung; // this track got a recording
    loaded.track = empty.track;
    CHECK(p.follows(loaded));
    p.open_track(osc, 120.0, 4);
    CHECK(p.reason() == "AN OSCILLATOR HAS NO RECORDING TO FIND NOTES IN");
    (void)p.set_choices({});

    // Notes found stay; the note beside TRACK SOUND names the other track.
    p.open_track(sung, 120.0, 4);
    CHECK(p.reason().empty());
    CHECK_FALSE(p.follows(osc)); // finding
    find(p);
    REQUIRE(p.phase() == HumPhase::notes);
    CHECK(p.read_track() == std::size_t{0});
    CHECK(p.read_label() == "T01");
    CHECK_FALSE(p.follows(osc));
    CHECK_FALSE(p.follows(breath));
    CHECK(pun::ui::hum_from_note(p, sung).empty());
    CHECK(pun::ui::hum_from_note(p, breath) == "T02 IS SELECTED: TAP TRACK SOUND TO READ IT");
    CHECK(pun::ui::hum_from_note(p, osc) == "T04 IS SELECTED: AN OSCILLATOR HAS NO RECORDING TO FIND NOTES IN");

    // No notes found: nothing to lose, another track is read.
    p.open_track(breath, 120.0, 4);
    find(p);
    REQUIRE(p.phase() == HumPhase::no_notes);
    CHECK_FALSE(p.follows(breath));
    CHECK(p.follows(sung));
    // A recording not read from a track (SING, issue #357) never follows.
    p.open(*breath.from.source, 120.0, 4);
    find(p);
    REQUIRE(p.phase() == HumPhase::no_notes);
    CHECK_FALSE(p.follows(sung));
    p.close();
    CHECK_FALSE(p.read_track());
}

TEST_CASE("hum panel: the FROM row, as it is and with SING", "[ui][hum]")
{
    for (const int width : {960, 1440}) {
        INFO(width);
        const auto now = pun::ui::layout_hum_panel(width, 444);
        CHECK(now.sing.empty());
        CHECK(now.sing_bars[0].empty());
        CHECK(now.track_sound.x == now.scales[0].x); // under nothing missing: in line with the rows below
        const auto sing = pun::ui::layout_hum_panel(width, 444, true);
        CHECK(sing.roll.y == now.roll.y);
        std::vector<pun::ui::Rect> row{sing.sing};
        row.insert(row.end(), sing.sing_bars.begin(), sing.sing_bars.end());
        row.push_back(sing.track_sound);
        for (std::size_t i = 0; i < row.size(); ++i) {
            CHECK(row[i].w >= 44);
            CHECK(row[i].h >= 44);
            CHECK(row[i].y == sing.from_label.y);
            CHECK(row[i].x >= (i == 0 ? sing.from_label.right() : row[i - 1].right()));
        }
        CHECK(sing.from_note.x >= sing.track_sound.right());
        CHECK(sing.from_note.w >= 200);
    }
}

TEST_CASE("hum preview: the demo states", "[ui][hum]")
{
    CHECK_FALSE(pun::ui::parse_hum_demo("loud"));
    const auto demo = pun::ui::parse_hum_demo("minor");
    REQUIRE(demo);
    HumPreview p;
    (void)p.set_choices(pun::ui::demo_hum_choices(*demo));
    p.open(pun::ui::demo_hum_source(*demo), 120.0, 4);
    find(p);
    CHECK(p.phase() == HumPhase::notes);
    CHECK(p.clip().beats == 8);
    CHECK(p.take().notes.size() == 9);
    p.open(pun::ui::demo_hum_source(*pun::ui::parse_hum_demo("none")), 120.0, 4);
    find(p);
    CHECK(p.phase() == HumPhase::no_notes);
}
