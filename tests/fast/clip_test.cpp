// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/clip.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <array>
#include <cstdint>
#include <vector>

using namespace pun::engine;

namespace {

constexpr std::array all_step_lengths = {
    StepLength::sixteenth,      StepLength::eighth,            StepLength::thirty_second,
    StepLength::eighth_triplet, StepLength::sixteenth_triplet, StepLength::thirty_second_triplet,
    StepLength::quarter,        StepLength::half,              StepLength::bar,
};

// Rebuilds a clip's notes from nothing but its step view: one row per used
// pitch, start cells toggled on, tie cells turned into length, velocity and
// accent copied. What the CLIP BAR would do from the cells it shows.
ClipContents rebuild_from_steps(const ClipContents& source)
{
    ClipContents rebuilt{source.name, source.beats, source.step, {}};
    for (const std::uint8_t pitch : used_pitches(source)) {
        const std::vector<StepCell> cells = row_steps(source, pitch);
        for (std::uint32_t s = 0; s < cells.size(); ++s) {
            if (cells[s].kind != StepCellKind::start) {
                continue;
            }
            std::uint32_t length = 1;
            while (s + length < cells.size() && cells[s + length].kind == StepCellKind::tie) {
                ++length;
            }
            rebuilt = toggle_step(std::move(rebuilt), pitch, s);
            rebuilt = set_step_length(std::move(rebuilt), pitch, s, length);
            rebuilt = set_step_velocity(std::move(rebuilt), pitch, s, cells[s].velocity);
            rebuilt = set_step_accent(std::move(rebuilt), pitch, s, cells[s].accent);
        }
    }
    return rebuilt;
}

} // namespace

TEST_CASE("clip ticks divide every step length exactly", "[clip]")
{
    CHECK(ticks_per_beat == 960);
    CHECK(ticks_per_bar == 3840);
    CHECK(ticks_per_step(StepLength::eighth) == 480);
    CHECK(ticks_per_step(StepLength::sixteenth) == 240);
    CHECK(ticks_per_step(StepLength::thirty_second) == 120);
    CHECK(ticks_per_step(StepLength::eighth_triplet) == 320);
    CHECK(ticks_per_step(StepLength::sixteenth_triplet) == 160);
    CHECK(ticks_per_step(StepLength::thirty_second_triplet) == 80);
    CHECK(ticks_per_step(StepLength::quarter) == 960); // ADR 0152
    CHECK(ticks_per_step(StepLength::half) == 1920);
    CHECK(ticks_per_step(StepLength::bar) == 3840);
    for (const StepLength step : all_step_lengths) {
        CHECK(ticks_per_bar % ticks_per_step(step) == 0);
        CHECK((ticks_per_step(step) >= ticks_per_beat || ticks_per_beat % ticks_per_step(step) == 0));
    }
    CHECK_FALSE(is_triplet(StepLength::quarter));
    CHECK_FALSE(is_triplet(StepLength::half));
    CHECK_FALSE(is_triplet(StepLength::bar));

    ClipContents c;
    CHECK(c.step == StepLength::sixteenth); // the default
    CHECK(step_count(c) == 16);
    c.step = StepLength::eighth_triplet;
    CHECK(step_count(c) == 12); // the CLIP BAR's 12 wider triplet cells
    c.beats = 8;
    c.step = StepLength::thirty_second;
    CHECK(step_count(c) == 64);
}

TEST_CASE("a clip keeps its notes sorted, inside the clip and without same-pitch overlaps", "[clip]")
{
    ClipContents c;
    c.name = "BASS";
    c.beats = 4;
    c.notes = {
        {64, 960, 240, 90, false},
        {60, 0, 2000, 100, false},  // overlaps the next 60: cut at 1000
        {60, 1000, 240, 80, true},
        {62, 0, 240, 0, false},     // velocity 0 -> 1
        {67, 3800, 500, 100, false}, // runs past the end: cut to 40
        {67, 3840, 100, 100, false}, // starts at the end: dropped
        {70, 480, 0, 100, false},   // zero length -> 1 tick
        {72, 240, 240, 50, false},  // two on the same tick: the last one given wins
        {72, 240, 480, 60, false},
        {200, 0, 240, 100, false},  // no such pitch: dropped
    };
    const Clip clip(7, 3, c);
    CHECK(clip.id() == 7);
    CHECK(clip.version() == 3);
    CHECK(clip.name() == "BASS");
    CHECK(clip.length_ticks() == 3840);

    const std::vector<ClipNote> expected = {
        {60, 0, 1000, 100, false}, {62, 0, 240, 1, false},     {72, 240, 480, 60, false},
        {70, 480, 1, 100, false},  {64, 960, 240, 90, false},  {60, 1000, 240, 80, true},
        {67, 3800, 40, 100, false},
    };
    CHECK(std::vector<ClipNote>(clip.notes().begin(), clip.notes().end()) == expected);
    CHECK(normalize(clip.contents()) == clip.contents()); // idempotent

    CHECK(clip.first_note_at_or_after(0) == 0);
    CHECK(clip.first_note_at_or_after(1) == 2);
    CHECK(clip.first_note_at_or_after(960) == 4);
    CHECK(clip.first_note_at_or_after(3801) == 7);

    ClipContents shorter = clip.contents();
    shorter.beats = 0; // clamped to 1 beat
    CHECK(normalize(shorter).beats == 1);
    shorter.beats = 4000;
    CHECK(normalize(shorter).beats == ClipContents::max_beats);
}

TEST_CASE("the step view shows starts, ties, velocity, accent and off-grid notes", "[clip]")
{
    ClipContents c; // 1 bar of 1/16
    c.notes = {
        {60, 0, 720, 100, false},  // steps 0, ties 1-2
        {60, 960, 240, 40, true},  // step 4
        {62, 250, 100, 70, false}, // off the grid, in step 1
        {62, 470, 20, 80, false},  // starts in 1/16 step 1 too: the cell shows the first; ends in step 2
    };
    c = normalize(c);
    const auto row60 = row_steps(c, 60);
    REQUIRE(row60.size() == 16);
    CHECK(row60[0] == StepCell{StepCellKind::start, 100, false, true});
    CHECK(row60[1] == StepCell{StepCellKind::tie, 100, false, true});
    CHECK(row60[2] == StepCell{StepCellKind::tie, 100, false, true});
    CHECK(row60[3].kind == StepCellKind::off);
    CHECK(row60[4] == StepCell{StepCellKind::start, 40, true, true});
    CHECK(row60[5].kind == StepCellKind::off);

    const auto row62 = row_steps(c, 62);
    CHECK(row62[0].kind == StepCellKind::off);
    CHECK(row62[1] == StepCell{StepCellKind::start, 70, false, false});
    CHECK(row62[2] == StepCell{StepCellKind::tie, 80, false, true});

    CHECK(used_pitches(c) == std::vector<std::uint8_t>{62, 60});
    CHECK(row_steps(c, 61) == std::vector<StepCell>(16));
}

TEST_CASE("toggling a step adds a one-step note, removes it, and splits a tie", "[clip]")
{
    const StepLength step = GENERATE(from_range(all_step_lengths));
    const ClipTick t = ticks_per_step(step);
    ClipContents c;
    c.beats = 16; // 4 steps even at 1 bar steps
    c.step = step;

    c = toggle_step(c, 60, 3, 90);
    REQUIRE(c.notes.size() == 1);
    CHECK(c.notes[0] == ClipNote{60, 3 * t, t, 90, false});
    c = toggle_step(c, 60, 3);
    CHECK(c.notes.empty());

    c = toggle_step(c, 60, 0);
    c = set_step_length(c, 60, 0, 4);
    CHECK(c.notes[0].length == 4 * t);
    c = toggle_step(c, 60, 2, 50); // tap on a tie: new note, the long one is cut there
    REQUIRE(c.notes.size() == 2);
    CHECK(c.notes[0] == ClipNote{60, 0, 2 * t, 100, false});
    CHECK(c.notes[1] == ClipNote{60, 2 * t, t, 50, false});

    // Out of the clip: unchanged.
    CHECK(toggle_step(c, 60, step_count(c)) == c);
}

TEST_CASE("setting a step's length swallows later notes of its row and stops at the clip's end", "[clip]")
{
    ClipContents c; // 1 bar of 1/16
    for (std::uint32_t s : {0u, 2u, 4u}) {
        c = toggle_step(c, 60, s);
    }
    c = toggle_step(c, 64, 1);
    c = set_step_length(c, 60, 0, 3); // runs over step 2
    const auto row = row_steps(c, 60);
    CHECK(row[0].kind == StepCellKind::start);
    CHECK(row[1].kind == StepCellKind::tie);
    CHECK(row[2].kind == StepCellKind::tie);
    CHECK(row[3].kind == StepCellKind::off);
    CHECK(row[4].kind == StepCellKind::start);
    CHECK(row_steps(c, 64)[1].kind == StepCellKind::start); // other rows untouched

    c = set_step_length(c, 60, 4, 100);
    CHECK(c.notes.back().end() == ticks_per_bar);
    c = set_step_length(c, 60, 4, 0); // at least one step
    CHECK(c.notes.back().length == 240);
    CHECK(set_step_length(c, 60, 5, 2) == c); // no note there

    c = set_step_velocity(c, 60, 4, 30);
    c = set_step_accent(c, 60, 4, true);
    CHECK(row_steps(c, 60)[4] == StepCell{StepCellKind::start, 30, true, true});
    c = set_step_velocity(c, 60, 4, 0); // clamped
    CHECK(row_steps(c, 60)[4].velocity == 1);
}

TEST_CASE("notes and the step view round-trip at every step length", "[clip]")
{
    const StepLength step = GENERATE(from_range(all_step_lengths));
    const ClipTick t = ticks_per_step(step);
    ClipContents c;
    c.name = "RT";
    c.beats = 8;
    c.step = step;
    const std::uint32_t steps = step_count(c);
    REQUIRE(steps * t == 2 * ticks_per_bar);

    // Edit through the step view: a pattern on three rows, with ties,
    // velocities and accents, and a note on the last step.
    for (std::uint32_t s = 0; s < steps; s += 3) {
        c = toggle_step(c, 36, s, static_cast<std::uint8_t>(20 + s % 100));
    }
    for (std::uint32_t s = 1; s < steps; s += 5) {
        c = toggle_step(c, 42, s);
        c = set_step_length(c, 42, s, 1 + s % 4);
        c = set_step_accent(c, 42, s, s % 2 == 0);
    }
    c = toggle_step(c, 48, steps - 1, 127, true);

    // The notes land exactly on step lines, whole steps long.
    for (const ClipNote& n : c.notes) {
        CHECK(n.start % t == 0);
        CHECK(n.length % t == 0);
        CHECK(n.end() <= c.length_ticks());
    }
    CHECK(c.notes.back() == ClipNote{48, (steps - 1) * t, t, 127, true});

    // Steps -> notes -> steps -> notes gives the same notes.
    const ClipContents rebuilt = rebuild_from_steps(c);
    CHECK(rebuilt == c);
    for (const std::uint8_t pitch : used_pitches(c)) {
        CHECK(row_steps(rebuilt, pitch) == row_steps(c, pitch));
    }

    // Notes written directly on the grid come back from their cells too.
    ClipContents direct{"D", 1, step, {}};
    for (std::uint32_t s = 0; s + 2 < step_count(direct); s += 4) {
        direct.notes.push_back({60, s * t, 2 * t, static_cast<std::uint8_t>(1 + s), s % 8 == 0});
        direct.notes.push_back({67, (s + 1) * t, t, 64, false});
    }
    direct = normalize(direct);
    CHECK(rebuild_from_steps(direct) == direct);
}

TEST_CASE("changing a clip's step length never moves its notes", "[clip]")
{
    ClipContents c;
    c.notes = {{60, 0, 480, 100, false}, {60, 960, 160, 100, false}};
    c = normalize(c);
    ClipContents eighths = c;
    eighths.step = StepLength::eighth;
    CHECK(normalize(eighths).notes == c.notes);
    const auto row = row_steps(eighths, 60);
    REQUIRE(row.size() == 8);
    CHECK(row[0].kind == StepCellKind::start);
    CHECK(row[1].kind == StepCellKind::off); // 480 ends on step 1's line
    CHECK(row[2].kind == StepCellKind::start);

    ClipContents triplets = c;
    triplets.step = StepLength::sixteenth_triplet; // 160 ticks
    const auto trow = row_steps(triplets, 60);
    REQUIRE(trow.size() == 24);
    CHECK(trow[0].kind == StepCellKind::start);
    CHECK(trow[2].kind == StepCellKind::tie);
    CHECK(trow[3].kind == StepCellKind::off);
    CHECK(trow[6] == StepCell{StepCellKind::start, 100, false, true});
}

TEST_CASE("1/4, 1/2 and 1 bar steps show the notes without moving them", "[clip]")
{
    // ADR 0152: the step is only the view. Two bars of 1/16 notes, one off
    // the coarser grids, one long.
    ClipContents c;
    c.beats = 8;
    c.notes = {ClipNote{60, 0, 240, 100, false},       ClipNote{60, 1200, 240, 80, false},
               ClipNote{60, 1920, 3840, 110, true},    ClipNote{62, 480, 240, 90, false}};
    c = normalize(c);
    const ClipContents original = c;

    ClipContents q = c;
    q.step = StepLength::quarter;
    REQUIRE(step_count(q) == 8);
    const auto qrow = row_steps(q, 60);
    CHECK(qrow[0] == StepCell{StepCellKind::start, 100, false, true});
    CHECK(qrow[1] == StepCell{StepCellKind::start, 80, false, false}); // 1200: in beat 2, off the grid
    CHECK(qrow[2] == StepCell{StepCellKind::start, 110, true, true});
    CHECK(qrow[3].kind == StepCellKind::tie);
    CHECK(qrow[5].kind == StepCellKind::tie);
    CHECK(qrow[6].kind == StepCellKind::off); // 1920 + 3840 ends on step 6's line
    CHECK_FALSE(row_steps(q, 62)[0].on_grid); // 480 in step 0, off the grid

    ClipContents h = c;
    h.step = StepLength::half;
    REQUIRE(step_count(h) == 4);
    const auto hrow = row_steps(h, 60);
    CHECK(hrow[0].kind == StepCellKind::start); // the first note of the step wins
    CHECK(hrow[0].on_grid);
    CHECK(hrow[1] == StepCell{StepCellKind::start, 110, true, true});
    CHECK(hrow[2].kind == StepCellKind::tie);
    CHECK(hrow[3].kind == StepCellKind::off);

    ClipContents b = c;
    b.step = StepLength::bar;
    REQUIRE(step_count(b) == 2);
    const auto brow = row_steps(b, 60);
    CHECK(brow[0].kind == StepCellKind::start);
    CHECK(brow[1].kind == StepCellKind::tie); // the long note runs into bar 2
    ClipContents one;
    one.step = StepLength::bar;
    CHECK(step_count(one) == 1); // a 1-bar clip at 1-bar steps is one cell

    // Changing the step changed no note.
    CHECK(q.notes == original.notes);
    CHECK(h.notes == original.notes);
    CHECK(b.notes == original.notes);

    // A tap places a one-step note.
    for (const StepLength step : {StepLength::quarter, StepLength::half, StepLength::bar}) {
        ClipContents e;
        e.beats = 16;
        e.step = step;
        e = toggle_step(e, 64, 1, 100);
        REQUIRE(e.notes.size() == 1);
        CHECK(e.notes[0] == ClipNote{64, ticks_per_step(step), ticks_per_step(step), 100, false});
    }
}
