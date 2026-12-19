// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Shared clips (issue #39, ADR 0056): a clip used on several tracks is
// copied when one of them edits it (copy on edit, no prompt), the track
// is repointed to the copy seamlessly while it plays, the other uses keep
// the original, and undo goes back to the shared clip. LINKED clips are
// edited in place for every use. + ADD LAST and REC copy too.

#include "support/offline_render.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/clip.hpp>
#include <pun/engine/clip_edit.hpp>
#include <pun/engine/clip_store.hpp>
#include <pun/engine/engine.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

using pun::engine::ClipContents;
using pun::engine::ClipEdit;
using pun::engine::ClipEditStatus;
using pun::engine::ClipId;
using pun::engine::ClipNote;
using pun::engine::ClipsPart;
using pun::engine::ClipStore;
using pun::engine::ClipTick;
using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::engine::EventType;
using pun::engine::TransportAction;
using pun::test::BlockSizes;
using pun::test::OfflineRenderOptions;
using pun::test::Script;

namespace {

constexpr double rate = 48000.0;
constexpr std::int64_t frames_per_beat = 24000; // 120 BPM at 48 kHz
constexpr ClipTick step = 240;                  // 1/16

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

std::int64_t frame(double beat)
{
    return static_cast<std::int64_t>(beat * static_cast<double>(frames_per_beat));
}

ClipNote note(std::uint8_t pitch, ClipTick start, ClipTick length)
{
    return ClipNote{pitch, start, length, 100, false};
}

ClipContents one_bar(std::vector<ClipNote> notes)
{
    ClipContents c;
    c.beats = 4;
    c.notes = std::move(notes);
    return pun::engine::normalize(std::move(c));
}

void render_to(Engine& engine, double to, Script script = {}, std::vector<Event>* events = nullptr,
               std::uint32_t block = 128)
{
    OfflineRenderOptions options;
    options.channels = 1;
    options.blocks = BlockSizes::fixed(block);
    options.script = std::move(script);
    options.events = events;
    (void)pun::test::render_offline(engine, frame(to) - engine.sample_time(), options);
}

struct NoteSeen {
    std::int64_t time;
    std::uint32_t clip;
    std::uint8_t track;
    std::uint8_t pitch;
    bool on;
    friend bool operator==(const NoteSeen&, const NoteSeen&) = default;
};

std::vector<NoteSeen> clip_notes(const std::vector<Event>& events, std::uint8_t track)
{
    std::vector<NoteSeen> out;
    for (const Event& e : events) {
        if (e.type == EventType::clip_note && e.payload.clip_note.track == track) {
            const auto& n = e.payload.clip_note;
            out.push_back({e.sample_time, n.clip, n.track, n.pitch, n.on});
        }
    }
    return out;
}

// Two tracks (0 and 2) playing one clip from frame 0.
struct Shared {
    Engine engine{manual_config()};
    ClipId id = 0;

    explicit Shared(std::vector<ClipNote> notes)
    {
        engine.prepare(rate, 128);
        id = engine.clip_store().create(one_bar(std::move(notes)));
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        REQUIRE(engine.play_clip(0, id));
        REQUIRE(engine.play_clip(2, id));
    }
};

// The set's UNDO (ADR 0477), its clips part: the engine's clips back to
// `to`. Returns the clips to let go of (Engine::let_go_clip).
std::vector<ClipId> undo_to(Engine& engine, const ClipsPart& to)
{
    std::vector<ClipId> let_go;
    REQUIRE(engine.restore_clips(engine.capture_clips(), to, let_go));
    return let_go;
}

} // namespace

TEST_CASE("shared clip: copy names are NAME 2, then the first free number (ADR 0362)", "[shared-clip][copy-name]")
{
    using pun::engine::copy_name;
    using pun::engine::copy_name_base;
    CHECK(copy_name_base("BASS_DROP") == "BASS_DROP");
    CHECK(copy_name_base("BASS_DROP 2") == "BASS_DROP");
    CHECK(copy_name_base("BASS_DROP 17") == "BASS_DROP");
    CHECK(copy_name_base("CLIP_012") == "CLIP_012"); // no space: not a copy number
    CHECK(copy_name_base("7") == "7");
    CHECK(copy_name_base(" 7") == " 7"); // nothing before the number: kept
    CHECK(copy_name_base("") == "");
    CHECK(copy_name("BASS_DROP", 2) == "BASS_DROP 2");
    // A long base is cut so the number stays: at most clip_copy_name_max bytes.
    CHECK(copy_name("ABCDEFGHIJKLMNOPQRSTU", 2) == "ABCDEFGHIJKLMN 2");
    CHECK(copy_name("ABCDEFGHIJKLMNOPQRSTU", 12).size() == pun::engine::clip_copy_name_max);
    CHECK(copy_name("ABCDEFGHIJKLM PQ", 3) == "ABCDEFGHIJKLM 3"); // no space left before the number
    CHECK(copy_name("ABCDEFGHIJKLM\xc3\x89Z", 2) == "ABCDEFGHIJKLM 2"); // never inside a UTF-8 character

    ClipStore store;
    ClipContents named = one_bar({note(60, 0, step)});
    named.name = "BASS_DROP";
    const ClipId a = store.create(named);
    const auto copy = [&](ClipId of) { return store.get(store.duplicate(of, store.get(of)->contents()))->name(); };
    CHECK(copy(a) == "BASS_DROP 2");
    CHECK(copy(a) == "BASS_DROP 3");
    // A copy of a copy: the next free number of the same base.
    const ClipId two = store.ids()[1];
    REQUIRE(store.get(two)->name() == "BASS_DROP 2");
    CHECK(copy(two) == "BASS_DROP 4");
    // The first free number: a removed copy's number is free again.
    REQUIRE(store.remove(two));
    CHECK(copy(a) == "BASS_DROP 2");

    // Saved names are kept as they are; a saved "X 2" copies to the next free.
    ClipContents saved = one_bar({note(60, 0, step)});
    saved.name = "LEAD 2";
    ClipContents saved_base = saved;
    saved_base.name = "LEAD";
    REQUIRE(store.assign({{1, saved_base}, {2, saved}}));
    CHECK(store.get(1)->name() == "LEAD");
    CHECK(store.get(2)->name() == "LEAD 2");
    CHECK(copy(2) == "LEAD 3");
    CHECK(copy(1) == "LEAD 4");

    // A long name keeps its number visible, and its copies count on.
    ClipContents long_name = saved;
    long_name.name = "VERY_LONG_CLIP_NAME_X";
    const ClipId l = store.create(long_name);
    CHECK(copy(l) == "VERY_LONG_CLIP 2");
    CHECK(copy(l) == "VERY_LONG_CLIP 3");
    CHECK(copy(store.ids().back()) == "VERY_LONG_CLIP 4");
    CHECK(store.get(l)->name() == "VERY_LONG_CLIP_NAME_X");
}

TEST_CASE("shared clip: duplicate names copies 2, 3, ... and never copies LINKED", "[shared-clip]")
{
    ClipStore store;
    const ClipId a = store.create(one_bar({note(60, 0, step)}));
    REQUIRE(store.get(a)->name() == "CLIP_001");
    REQUIRE(store.set_linked(a, true));
    const ClipId b = store.duplicate(a, store.get(a)->contents());
    const ClipId c = store.duplicate(a, store.get(a)->contents());
    const ClipId d = store.duplicate(b, store.get(b)->contents()); // a copy of a copy: the same family
    CHECK(store.get(b)->name() == "CLIP_001 2");
    CHECK(store.get(c)->name() == "CLIP_001 3");
    CHECK(store.get(d)->name() == "CLIP_001 4");
    CHECK(store.get(b)->version() == 1);
    CHECK(store.linked(a));
    CHECK_FALSE(store.linked(b));
    ClipContents renamed = store.get(a)->contents();
    renamed.name = "BASSLINE";
    CHECK(store.get(store.duplicate(a, renamed))->name() == "BASSLINE");
    CHECK(store.duplicate(99, {}) == pun::engine::no_clip);
    CHECK_FALSE(store.set_linked(99, true));
    REQUIRE(store.remove(a));
    CHECK_FALSE(store.linked(a));
}

TEST_CASE("shared clip: editing on track 3 copies; track 1 is unchanged; undo restores the link",
          "[shared-clip][engine]")
{
    Shared s({note(60, 0, step)});
    Engine& engine = s.engine;
    std::vector<Event> events;
    render_to(engine, 1.0, {}, &events);
    auto usage = engine.clip_usage(s.id);
    CHECK(usage.tracks == std::vector<std::uint32_t>{0, 2});
    CHECK(usage.shared());
    CHECK_FALSE(usage.linked);

    // On beat 1: a note at beat 2 (step 8), from track 2's use.
    const ClipsPart before = engine.capture_clips();
    const auto r = engine.edit_clip(s.id, ClipEdit::toggle(64, 8), false, 2);
    REQUIRE(r);
    REQUIRE(r.copied);
    CHECK(r.original == s.id);
    CHECK(r.clip != s.id);
    CHECK(r.kept_by == std::vector<std::uint32_t>{0});
    CHECK(engine.clip_store().get(r.clip)->name() == "CLIP_001 2");
    CHECK(engine.clip_store().get(s.id)->version() == 1); // the original is untouched
    CHECK(engine.clip_store().get(s.id)->notes().size() == 1);
    // Who uses what, at once (before the audio thread took the repoint).
    CHECK(engine.clip_usage(s.id).tracks == std::vector<std::uint32_t>{0});
    CHECK(engine.clip_usage(r.clip).tracks == std::vector<std::uint32_t>{2});
    CHECK(engine.current_track_clip(2).playing == r.clip);

    render_to(engine, 3.0, {}, &events);
    CHECK(engine.track_clip(2).playing == r.clip);
    CHECK(engine.track_clip(0).playing == s.id);

    // Undo (the set's): track 2 goes back to the shared clip; the copy goes
    // once unused.
    CHECK(undo_to(engine, before) == std::vector<ClipId>{r.clip});
    CHECK(engine.clip_usage(s.id).tracks == std::vector<std::uint32_t>{0, 2});
    render_to(engine, 4.0 + 3.0, {}, &events);
    CHECK(engine.track_clip(2).playing == s.id);
    CHECK(engine.let_go_clip(r.clip) == Engine::ClipLetGo::gone);
    CHECK(engine.clip_store().get(r.clip) == nullptr);

    // Track 0 never heard 64; track 2 heard it once, on beat 2, from the copy.
    const auto ons = [&](std::uint8_t track) {
        std::vector<std::pair<std::int64_t, std::uint8_t>> v;
        for (const NoteSeen& n : clip_notes(events, track)) {
            if (n.on) {
                v.emplace_back(n.time, n.pitch);
            }
        }
        return v;
    };
    const std::vector<std::pair<std::int64_t, std::uint8_t>> t0 = {{0, 60}, {frame(4.0), 60}};
    const std::vector<std::pair<std::int64_t, std::uint8_t>> t2 = {{0, 60}, {frame(2.0), 64}, {frame(4.0), 60}};
    CHECK(ons(0) == t0);
    CHECK(ons(2) == t2);
}

TEST_CASE("shared clip: edits to a LINKED clip reach both tracks", "[shared-clip][engine]")
{
    Shared s({note(60, 0, step)});
    Engine& engine = s.engine;
    REQUIRE(engine.set_clip_linked(s.id, true));
    CHECK(engine.clip_linked(s.id));
    std::vector<Event> events;
    render_to(engine, 1.0, {}, &events);
    const ClipsPart before = engine.capture_clips();
    const auto r = engine.edit_clip(s.id, ClipEdit::toggle(64, 8), false, 2);
    REQUIRE(r);
    CHECK_FALSE(r.copied);
    CHECK(r.clip == s.id);
    CHECK(engine.clip_store().size() == 1);
    CHECK(engine.clip_usage(s.id).tracks == std::vector<std::uint32_t>{0, 2});
    CHECK(engine.clip_usage(s.id).linked);
    render_to(engine, 3.0, {}, &events);
    for (const std::uint8_t t : {std::uint8_t{0}, std::uint8_t{2}}) {
        const auto notes = clip_notes(events, t);
        CHECK(std::count_if(notes.begin(), notes.end(), [](const NoteSeen& n) {
                  return n.on && n.pitch == 64 && n.time == frame(2.0);
              }) == 1);
    }
    // Undo is in place too, for both.
    CHECK(undo_to(engine, before).empty());
    CHECK(engine.clip_store().get(s.id)->notes().size() == 1);
    CHECK(engine.clip_usage(s.id).tracks == std::vector<std::uint32_t>{0, 2});
}

TEST_CASE("shared clip: a clip with one use (or no track named) is edited in place", "[shared-clip][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 128);
    const ClipId id = engine.clip_store().create(one_bar({note(60, 0, step)}));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.play_clip(1, id));
    render_to(engine, 0.5);
    auto r = engine.edit_clip(id, ClipEdit::toggle(64, 8), false, 1);
    REQUIRE(r);
    CHECK_FALSE(r.copied);
    CHECK(r.clip == id);
    REQUIRE(engine.play_clip(3, id));
    render_to(engine, 1.0);
    r = engine.edit_clip(id, ClipEdit::toggle(65, 9)); // no use named: the clip itself
    REQUIRE(r);
    CHECK_FALSE(r.copied);
    CHECK(engine.clip_store().size() == 1);
    // A track that doesn't use it, while two others do: a copy nobody plays yet.
    r = engine.edit_clip(id, ClipEdit::toggle(66, 10), false, 5);
    REQUIRE(r.copied);
    CHECK(r.kept_by == std::vector<std::uint32_t>{1, 3});
    CHECK(engine.clip_usage(r.clip).tracks.empty());
}

TEST_CASE("shared clip: the repoint is seamless: a sounding note keeps sounding, no extra events",
          "[shared-clip][engine]")
{
    // A long note (beats 0..3) sounding on both tracks when track 2 copies.
    for (const std::uint32_t block : {64u, 128u, 1000u}) {
        Shared s({note(60, 0, 12 * step)});
        Engine& engine = s.engine;
        std::vector<Event> events;
        render_to(engine, 1.0, {}, &events, block);
        const auto r = engine.edit_clip(s.id, ClipEdit::toggle(72, 14), false, 2); // a note after it
        REQUIRE(r.copied);
        render_to(engine, 4.0, {}, &events, block);
        const std::vector<NoteSeen> want = {
            {0, s.id, 2, 60, true},
            {frame(3.0), r.clip, 2, 60, false}, // its natural end, reported with the copy's id
            {frame(3.5), r.clip, 2, 72, true},
            {frame(3.75), r.clip, 2, 72, false},
        };
        CHECK(clip_notes(events, 2) == want);
        const std::vector<NoteSeen> want0 = {{0, s.id, 0, 60, true}, {frame(3.0), s.id, 0, 60, false}};
        CHECK(clip_notes(events, 0) == want0);
        // The steps go on without a gap: one step event per step on track 2.
        std::vector<std::uint16_t> steps;
        for (const Event& e : events) {
            if (e.type == EventType::clip_step && e.payload.clip_step.track == 2 && e.payload.clip_step.playing) {
                steps.push_back(e.payload.clip_step.step);
            }
        }
        REQUIRE(steps.size() == 16);
        for (std::size_t i = 0; i < steps.size(); ++i) {
            CHECK(steps[i] == i);
        }
    }
}

TEST_CASE("shared clip: a drag that copied goes on in the copy; undo goes back to the shared clip",
          "[shared-clip][engine]")
{
    Shared s({note(60, 0, step)});
    Engine& engine = s.engine;
    render_to(engine, 0.5);
    const ClipsPart before = engine.capture_clips();
    auto r = engine.edit_clip(s.id, ClipEdit::toggle(64, 8), false, 2);
    REQUIRE(r.copied);
    const ClipId copy = r.clip;
    // The drag goes on in the copy (the CLIP BAR follows result.clip).
    for (int i = 0; i < 3; ++i) {
        r = engine.edit_clip(copy, ClipEdit::toggle(static_cast<std::uint8_t>(65 + i), 9), true, 2);
        REQUIRE(r);
        CHECK_FALSE(r.copied);
        CHECK(r.clip == copy);
    }
    CHECK(engine.clip_store().size() == 2);
    const ClipsPart dragged = engine.capture_clips();
    // A second gesture, in the copy.
    REQUIRE(engine.edit_clip(copy, ClipEdit::toggle(70, 3), false, 2));
    CHECK(engine.clip_store().get(copy)->notes().size() == 6);
    CHECK(undo_to(engine, dragged).empty()); // the second gesture
    CHECK(engine.clip_store().get(copy)->notes().size() == 5);
    CHECK(undo_to(engine, before) == std::vector<ClipId>{copy}); // the drag, with the copy
    CHECK(engine.current_track_clip(2).current() == s.id);
    render_to(engine, 1.0);
    CHECK(engine.let_go_clip(copy) == Engine::ClipLetGo::gone);
    CHECK(engine.clip_store().size() == 1);
    CHECK(engine.clip_store().get(s.id)->notes().size() == 1);
}

TEST_CASE("shared clip: undo of an edit and the copy right after it, before the audio thread took either",
          "[shared-clip][engine]")
{
    Shared s({note(60, 0, step)});
    Engine& engine = s.engine;
    render_to(engine, 0.5);
    const ClipsPart before = engine.capture_clips();
    const auto r = engine.edit_clip(s.id, ClipEdit::toggle(64, 8), false, 2);
    REQUIRE(r.copied);
    CHECK(undo_to(engine, before) == std::vector<ClipId>{r.clip});
    CHECK(engine.let_go_clip(r.clip) == Engine::ClipLetGo::used); // the audio thread may still play it
    CHECK(engine.clip_store().get(r.clip) != nullptr);
    std::vector<Event> events;
    render_to(engine, 3.0, {}, &events);
    CHECK(engine.track_clip(2).playing == s.id);
    CHECK(engine.track_clip(2).repoints == 2);
    CHECK(engine.let_go_clip(r.clip) == Engine::ClipLetGo::gone);
    for (const NoteSeen& n : clip_notes(events, 2)) {
        CHECK(n.pitch != 64);
    }
}

TEST_CASE("shared clip: a pending clip is repointed too; the copy plays when it launches",
          "[shared-clip][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 128);
    const ClipId id = engine.clip_store().create(one_bar({note(60, 0, step)}));
    REQUIRE(engine.launch_clip(0, id)); // pending until the transport starts
    REQUIRE(engine.launch_clip(1, id));
    render_to(engine, 0.25);
    CHECK(engine.clip_usage(id).tracks == std::vector<std::uint32_t>{0, 1});
    const auto r = engine.edit_clip(id, ClipEdit::toggle(64, 0), false, 1);
    REQUIRE(r.copied);
    render_to(engine, 0.5);
    CHECK(engine.track_clip(1).pending == r.clip);
    CHECK(engine.track_clip(0).pending == id);
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    std::vector<Event> events;
    render_to(engine, 6.0, {}, &events); // PLAY starts on the next bar line (beat 4)
    CHECK(engine.track_clip(1).playing == r.clip);
    bool heard = false;
    for (const NoteSeen& n : clip_notes(events, 1)) {
        heard = heard || (n.on && n.pitch == 64 && n.clip == r.clip);
    }
    CHECK(heard);
    for (const NoteSeen& n : clip_notes(events, 0)) {
        CHECK(n.pitch == 60);
    }
}

TEST_CASE("shared clip: + ADD LAST into a shared clip goes into a copy", "[shared-clip][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 256);
    const ClipId id = engine.clip_store().create(one_bar({note(48, 0, step)}));
    REQUIRE(engine.launch_clip(0, id));
    REQUIRE(engine.launch_clip(1, id));
    Script script;
    script.push_back({frame(0.5), Command::make_note_on(60, 1.0f)}); // selected track: 0
    script.push_back({frame(0.75), Command::make_note_off(60)});
    render_to(engine, 4.2, script);
    const ClipsPart before = engine.capture_clips();
    const auto r = engine.add_last(0);
    REQUIRE(r.clip != pun::engine::no_clip);
    CHECK(r.copied_from == id);
    CHECK(r.kept_by == std::vector<std::uint32_t>{1});
    CHECK(r.previous == engine.clip_store().get(id));
    CHECK(engine.clip_store().get(id)->notes().size() == 1);
    CHECK(engine.clip_store().get(r.clip)->notes().size() == 2);
    CHECK(engine.clip_usage(r.clip).tracks == std::vector<std::uint32_t>{0});
    CHECK(undo_to(engine, before) == std::vector<ClipId>{r.clip});
    CHECK(engine.clip_usage(id).tracks == std::vector<std::uint32_t>{0, 1});
}

TEST_CASE("shared clip: REC into a shared clip records into a copy; a pass with nothing goes back",
          "[shared-clip][engine]")
{
    Engine engine(manual_config());
    engine.prepare(rate, 512);
    const ClipId id = engine.clip_store().create(one_bar({note(48, 0, step)}));
    REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
    REQUIRE(engine.play_clip(0, id));
    REQUIRE(engine.play_clip(1, id));
    render_to(engine, 2.0);
    (void)engine.update_recording();

    std::vector<pun::engine::RecordResult> done;
    const auto run_to = [&](double beat, const Script& script) {
        while (engine.sample_time() < frame(beat)) {
            OfflineRenderOptions options;
            options.channels = 1;
            options.blocks = BlockSizes::fixed(128);
            const std::int64_t from = engine.sample_time();
            const std::int64_t n = std::min<std::int64_t>(frame(beat) - from, frame(0.1));
            for (const auto& c : script) {
                if (c.time >= from && c.time < from + n) {
                    options.script.push_back(c);
                }
            }
            (void)pun::test::render_offline(engine, n, options);
            for (auto& r : engine.update_recording()) {
                done.push_back(std::move(r));
            }
        }
    };

    // A pass that records a note: into a copy.
    const ClipsPart before = engine.capture_clips();
    REQUIRE(engine.press_rec(0)); // starts at 4
    CHECK(engine.clip_usage(id).tracks == std::vector<std::uint32_t>{1});
    CHECK_FALSE(engine.clip_recording(id)); // the original stays free for its other use
    Script script;
    script.push_back({frame(5.0), Command::make_note_on(60, 1.0f)});
    script.push_back({frame(5.25), Command::make_note_off(60)});
    run_to(6.0, script);
    REQUIRE(engine.press_rec(0)); // stops at 8
    run_to(8.5, script);
    REQUIRE(done.size() == 1);
    CHECK(done[0].copied_from == id);
    CHECK(done[0].kept_by == std::vector<std::uint32_t>{1});
    const ClipId copy = done[0].clip;
    CHECK(copy != id);
    CHECK(engine.clip_store().get(copy)->notes().size() == 2);
    CHECK(engine.clip_store().get(id)->notes().size() == 1);
    CHECK(engine.track_clip(0).playing == copy);
    CHECK(engine.track_clip(1).playing == id);
    CHECK(undo_to(engine, before) == std::vector<ClipId>{copy}); // the set's UNDO
    run_to(9.0, {});
    CHECK(engine.track_clip(0).playing == id);
    CHECK(engine.let_go_clip(copy) == Engine::ClipLetGo::gone);
    CHECK(engine.clip_store().get(copy) == nullptr);

    // A pass that records nothing: back to the shared clip, no copy left.
    REQUIRE(engine.press_rec(0)); // starts at 12
    run_to(13.0, {});
    REQUIRE(engine.press_rec(0)); // stops at 16
    run_to(16.5, {});
    REQUIRE(done.size() == 2);
    CHECK_FALSE(done[1].changed);
    CHECK(done[1].clip == id);
    CHECK(done[1].copied_from == pun::engine::no_clip);
    run_to(17.0, {});
    CHECK(engine.track_clip(0).playing == id);
    CHECK(engine.clip_store().size() == 1);
}
