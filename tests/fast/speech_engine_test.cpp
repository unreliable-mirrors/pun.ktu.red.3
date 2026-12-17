// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SPEECH in the engine (issue #350, ADR 0374), with synthetic speech (a tone
// per syllable, support/test_speech.hpp): which syllable a clip's notes say
// (order, wrapping, loops, launches, joined part-way, chords, MIDI FX) and
// live notes; a TEXT per clip, the default, one not rendered yet; HEAR, the
// export, duplicate track and sets carry it; determinism; the audio-thread
// guard.

#include "support/realtime_stress.hpp"
#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/export_render.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

using Catch::Approx;
using namespace pun::engine;
using pun::test::speech_settings;
using pun::test::syllable_hz;
using pun::test::tone_speech;

namespace {

constexpr double rate = 48000.0;
constexpr std::size_t beat = 24000; // frames at 120 BPM
constexpr std::size_t bar = 4 * beat;

EngineConfig manual_config()
{
    EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// A SPEECH zone: the default text "default", 4 syllables from 300 Hz.
SamplerZone speech_zone(SpeechWords words = SpeechWords::syllables, std::vector<SpeechRender> more = {})
{
    more.push_back({"default", tone_speech(4)});
    SamplerZone z;
    z.speech = SpeechSound::make(speech_settings("default", words), std::move(more));
    z.amp = pun::test::instant_envelope();
    return z;
}

std::unique_ptr<ProjectSnapshot> snapshot(const SamplerZone& z)
{
    auto s = std::make_unique<ProjectSnapshot>();
    s->zone = z;
    return s;
}

std::span<const float> part(const std::vector<float>& v, std::size_t from, std::size_t to)
{
    return std::span(v).subspan(from, to - from);
}

ClipNote note(ClipTick start, ClipTick length, std::uint8_t pitch = 60)
{
    ClipNote n;
    n.pitch = pitch;
    n.start = start;
    n.length = length;
    n.velocity = 127;
    return n;
}

// `count` notes on the eighths, from the clip's start.
ClipContents eighths(int count, std::uint32_t beats, std::string text = {})
{
    ClipContents c;
    c.beats = beats;
    c.text = std::move(text);
    for (int i = 0; i < count; ++i) {
        c.notes.push_back(note(static_cast<ClipTick>(480 * i), 360));
    }
    return c;
}

struct Rig {
    Engine engine;
    std::vector<float> out;
    std::uint32_t block = 128;
    std::int64_t played_at = -1; // the transport's last start

    explicit Rig(const SamplerZone& z) : engine(manual_config())
    {
        engine.prepare(rate, 512);
        engine.publish(0, snapshot(z));
    }
    void render_to(std::size_t to)
    {
        while (out.size() < to) {
            const auto n = static_cast<std::uint32_t>(std::min<std::size_t>(block, to - out.size()));
            const std::size_t at = out.size();
            out.resize(at + n, 0.0f);
            std::vector<float> right(n, 0.0f);
            float* outputs[2] = {out.data() + at, right.data()};
            engine.render(outputs, 2, n);
            Event e{};
            while (engine.pop_event(e)) {
                if (e.type == EventType::transport && e.payload.transport.playing) {
                    played_at = e.sample_time;
                }
            }
            collect();
        }
    }
    // Every voice started (layer A): when, its note and the syllable it says.
    struct Started {
        std::int64_t at = 0;
        int note = 0;
        int syllable = -1;
    };
    std::vector<Started> started;
    void collect()
    {
        const VoicePool& pool = engine.voices();
        for (std::size_t s = 0; s < pool.voice_count(); ++s) {
            const VoiceInfo v = pool.info(s, SoundSlot::a);
            if (v.stage == AmpEnvelope::Stage::idle) {
                continue;
            }
            const bool seen = std::any_of(started.begin(), started.end(), [&](const Started& x) {
                return x.at == v.start_time && x.note == static_cast<int>(v.note);
            });
            if (!seen) {
                started.push_back({v.start_time, static_cast<int>(v.note), v.syllable});
            }
        }
    }
    // The syllable of each 1/16 step from `from` (-1: no voice started
    // there, -2: its voices say different ones); `notes`: how many voices
    // started on each.
    [[nodiscard]] std::vector<int> steps_sung(std::size_t from, int count, std::vector<int>* notes = nullptr) const
    {
        std::vector<int> sung(static_cast<std::size_t>(count), -1);
        if (notes != nullptr) {
            notes->assign(static_cast<std::size_t>(count), 0);
        }
        constexpr std::int64_t step = beat / 4;
        for (const Started& s : started) {
            const std::int64_t d = s.at - static_cast<std::int64_t>(from);
            if (d < 0 || d % step != 0 || d / step >= count) {
                continue;
            }
            const auto i = static_cast<std::size_t>(d / step);
            sung[i] = sung[i] == -1 || sung[i] == s.syllable ? s.syllable : -2;
            if (notes != nullptr) {
                ++(*notes)[i];
            }
        }
        return sung;
    }
    void render(std::size_t frames) { render_to(out.size() + frames); }
    void play() { REQUIRE(engine.push_command(Command::make_transport(TransportAction::start))); }
    void stop() { REQUIRE(engine.push_command(Command::make_transport(TransportAction::stop))); }
    void press(std::uint8_t key) { REQUIRE(engine.push_command(Command::make_note_on(key, 1.0f))); }
    void let_go(std::uint8_t key) { REQUIRE(engine.push_command(Command::make_note_off(key))); }
    // From silence, the clip alone from its start; returns where it starts.
    std::size_t start(ClipId id)
    {
        stop();
        render(beat);
        REQUIRE(engine.launch_clip(0, id, LaunchQuantize::immediate));
        return play_now();
    }
    // PLAY, up to its bar line; returns it.
    std::size_t play_now()
    {
        play();
        for (played_at = -1; played_at < 0;) {
            render(block);
        }
        return static_cast<std::size_t>(played_at);
    }

    // The syllable said from `at` on (of the tones from `first`): -1 silence, -2 something else.
    [[nodiscard]] int said(std::size_t at, double first = 300.0) const
    {
        const auto v = part(out, at + 3000, at + 7000); // inside the vowel
        if (pun::test::peak(v) < 0.02) {
            return -1;
        }
        const double hz = pun::test::peak_frequency(v, rate, 100.0, 3000.0);
        const auto i = static_cast<int>(std::lround((hz - first) / 100.0));
        return i >= 0 && std::abs(syllable_hz(i, first) - hz) < 15.0 ? i : -2;
    }
    // What each eighth from `at` says.
    [[nodiscard]] std::vector<int> eighths_said(std::size_t at, int count, double first = 300.0) const
    {
        std::vector<int> v;
        for (int i = 0; i < count; ++i) {
            v.push_back(said(at + static_cast<std::size_t>(i) * beat / 2, first));
        }
        return v;
    }
};

using Said = std::vector<int>;

} // namespace

TEST_CASE("speech clips: each note the next syllable, the same in every loop and every launch", "[speech][engine][clips]")
{
    Rig r(speech_zone());
    // 6 notes over 4 syllables: they wrap, and each loop starts from the first.
    const ClipId id = r.engine.clip_store().create(eighths(6, 3));
    const std::size_t at = r.start(id);
    r.render(8 * beat);
    const Said loop{0, 1, 2, 3, 0, 1};
    CHECK(r.eighths_said(at, 6) == loop);
    CHECK(r.eighths_said(at + 3 * beat, 6) == loop);
    CHECK(r.eighths_said(at + 6 * beat, 3) == Said{0, 1, 2});
    // Stopped part-way and launched again: the same words.
    const std::size_t again = r.start(id);
    r.render(3 * beat);
    CHECK(r.eighths_said(again, 6) == loop);
}

TEST_CASE("speech clips: joined part-way, a note says what it always says", "[speech][engine][clips]")
{
    Rig r(speech_zone());
    const ClipId id = r.engine.clip_store().create(eighths(8, 4));
    const std::size_t at = r.out.size();
    r.play();
    r.render(2 * beat + 600);
    REQUIRE(r.engine.play_clip(0, id)); // at the transport's place: in the clip's middle
    r.render(6 * beat);
    CHECK(r.eighths_said(at + 2 * beat + beat / 2, 3) == Said{1, 2, 3});
    CHECK(r.eighths_said(at + bar, 6) == Said{0, 1, 2, 3, 0, 1});
}

TEST_CASE("speech clips: a chord sings one syllable; an ARP's steps the next ones", "[speech][engine][clips][midi-fx]")
{
    // Two notes an octave apart on each beat: both say the beat's syllable.
    Rig r(speech_zone());
    ClipContents chords;
    chords.beats = 4;
    for (int b = 0; b < 4; ++b) {
        chords.notes.push_back(note(static_cast<ClipTick>(960 * b), 480));
        chords.notes.push_back(note(static_cast<ClipTick>(960 * b + 4), 480, 72));
    }
    std::size_t start = r.start(r.engine.clip_store().create(chords));
    r.render(bar);
    for (int b = 0; b < 4; ++b) {
        CAPTURE(b);
        CHECK(r.said(start + static_cast<std::size_t>(b) * beat) == b);
    }

    // An ARP over one long note per beat (issue #424, ADR 0449): every step
    // the next syllable, on through the notes (16 steps over 4 syllables).
    Rig a(speech_zone());
    REQUIRE(a.engine.set_track_midi_fx(0, 0, MidiFxType::arp));
    ClipContents longs;
    longs.beats = 4;
    for (int b = 0; b < 4; ++b) {
        longs.notes.push_back(note(static_cast<ClipTick>(960 * b), 960));
    }
    start = a.start(a.engine.clip_store().create(longs));
    a.render(bar);
    for (int b = 0; b < 4; ++b) {
        for (int step = 0; step < 4; ++step) {
            CAPTURE(b, step);
            const std::size_t at = start + static_cast<std::size_t>(b) * beat + static_cast<std::size_t>(step) * beat / 4;
            const auto v = part(a.out, at + 2400, at + 5400);
            CHECK(pun::test::peak(v) > 0.05);
            CHECK(pun::test::peak_frequency(v, rate, 100.0, 1500.0) == Approx(syllable_hz((4 * b + step) % 4)).margin(15.0));
        }
    }
}

namespace {

// 16 syllables, so the counts below don't wrap.
SamplerZone speech_zone16()
{
    SamplerZone z;
    z.speech = SpeechSound::make(speech_settings("default"), {{"default", tone_speech(16)}});
    z.amp = pun::test::instant_envelope();
    return z;
}

// One note a beat, each a beat long.
ClipContents beat_notes()
{
    ClipContents c;
    c.beats = 4;
    for (int b = 0; b < 4; ++b) {
        c.notes.push_back(note(static_cast<ClipTick>(960 * b), 960));
    }
    return c;
}

// The 16 steps of beat_notes() through an ARP at 1/16 (issue #424, ADR
// 0449): on through the bar, 0 to 15.
Said arp_bar()
{
    Said s;
    for (int i = 0; i < 16; ++i) {
        s.push_back(i);
    }
    return s;
}

} // namespace

TEST_CASE("speech clips: an ARP's steps count on through the syllables, the same each pass, launch and join",
          "[speech][engine][clips][midi-fx]")
{
    // The ARP alone, and with an effect after it that passes the step on.
    for (const MidiFxType after : {MidiFxType::none, MidiFxType::offset, MidiFxType::glide}) {
        CAPTURE(static_cast<int>(after));
        Rig r(speech_zone16());
        REQUIRE(r.engine.set_track_midi_fx(0, 0, MidiFxType::arp));
        if (after != MidiFxType::none) {
            REQUIRE(r.engine.set_track_midi_fx(0, 1, after));
        }
        const ClipId id = r.engine.clip_store().create(beat_notes());
        const std::size_t at = r.start(id);
        r.render(2 * bar + beat);
        CHECK(r.steps_sung(at, 16) == arp_bar());
        CHECK(r.steps_sung(at + bar, 16) == arp_bar()); // the next pass
        CHECK(r.steps_sung(at + 2 * bar, 4) == Said{0, 1, 2, 3});
        // Launched again: the same.
        const std::size_t again = r.start(id);
        r.render(bar + beat);
        CHECK(r.steps_sung(again, 16) == arp_bar());
    }

    // Joined part-way (in beat 2): from the next note on, what the pass
    // sings there (its steps 12 to 15), then the whole pass.
    Rig j(speech_zone16());
    REQUIRE(j.engine.set_track_midi_fx(0, 0, MidiFxType::arp));
    const ClipId id = j.engine.clip_store().create(beat_notes());
    const std::size_t at = j.out.size();
    j.play();
    j.render(2 * beat + 600);
    REQUIRE(j.engine.play_clip(0, id));
    j.render(bar + 2 * beat);
    CHECK(j.steps_sung(at + 3 * beat, 4) == Said{12, 13, 14, 15});
    CHECK(j.steps_sung(at + bar, 16) == arp_bar());

    // Launched at once half a step off the grid: the clip's tick 0 falls
    // between the ARP's steps; they count from the clip's own start, 16 a
    // pass, and the next pass from the first again.
    Rig k(speech_zone16());
    REQUIRE(k.engine.set_track_midi_fx(0, 0, MidiFxType::arp));
    const ClipId kid = k.engine.clip_store().create(beat_notes());
    const std::size_t played = k.play_now();
    k.render_to(played + beat + 3000);
    REQUIRE(k.engine.launch_clip(0, kid, LaunchQuantize::immediate));
    k.render(2 * bar);
    Said sung;
    for (const auto& s : k.started) {
        sung.push_back(s.syllable);
    }
    REQUIRE(sung.size() >= 20);
    sung.resize(20);
    CHECK(sung == Said{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0, 1, 2, 3});
}

TEST_CASE("speech clips: an ARP over notes with rests counts only the steps it plays", "[speech][engine][clips][midi-fx]")
{
    // Half-beat notes, one a beat: 2 steps each, on through the text.
    Rig r(speech_zone16());
    REQUIRE(r.engine.set_track_midi_fx(0, 0, MidiFxType::arp));
    ClipContents c;
    c.beats = 4;
    for (int b = 0; b < 4; ++b) {
        c.notes.push_back(note(static_cast<ClipTick>(960 * b), 480));
    }
    const ClipId id = r.engine.clip_store().create(c);
    const std::size_t at = r.start(id);
    r.render(2 * bar + beat);
    const Said pass{0, 1, -1, -1, 2, 3, -1, -1, 4, 5, -1, -1, 6, 7, -1, -1};
    CHECK(r.steps_sung(at, 16) == pass);
    CHECK(r.steps_sung(at + bar, 16) == pass);

    // Overlapping notes (a long one under short ones) count each step once.
    Rig o(speech_zone16());
    REQUIRE(o.engine.set_track_midi_fx(0, 0, MidiFxType::arp));
    ClipContents over;
    over.beats = 4;
    over.notes.push_back(note(0, 1920, 60));
    over.notes.push_back(note(480, 240, 64));
    over.notes.push_back(note(2880, 960, 67));
    const std::size_t oat = o.start(o.engine.clip_store().create(over));
    o.render(bar + beat);
    CHECK(o.steps_sung(oat, 16) == Said{0, 1, 2, 3, 4, 5, 6, 7, -1, -1, -1, -1, 8, 9, 10, 11});
}

TEST_CASE("speech clips: an ARP with LATCH counts from the pass's first note", "[speech][engine][clips][midi-fx]")
{
    Rig r(speech_zone16());
    REQUIRE(r.engine.set_track_midi_fx(0, 0, MidiFxType::arp));
    REQUIRE(r.engine.set_track_midi_fx_param(0, 0, ArpMidiEffect::latch, 1.0f));
    ClipContents c;
    c.beats = 4;
    c.notes.push_back(note(960, 480)); // beat 1, half a beat
    const ClipId id = r.engine.clip_store().create(c);
    const std::size_t at = r.start(id);
    r.render(2 * bar + beat);
    Said first(16, -1);
    for (int i = 4; i < 16; ++i) {
        first[static_cast<std::size_t>(i)] = i - 4;
    }
    CHECK(r.steps_sung(at, 16) == first);
    // The next pass: the latch plays on in beat 0, from the pass's start;
    // from the note on, the same as the first pass.
    Said next = first;
    for (int i = 0; i < 4; ++i) {
        next[static_cast<std::size_t>(i)] = i;
    }
    CHECK(r.steps_sung(at + bar, 16) == next);
}

TEST_CASE("speech clips: an ARP at 1 BAR or 1/2 counts its steps, in 4/4 and in 3/4", "[speech][engine][clips][midi-fx]")
{
    // Issue #437 (ADR 0459): two-bar clips, the ARP's steps from the clip's
    // first note on, each the next syllable, the same in the next pass. 3/4
    // starts on beat 4 (its anchor not a multiple of 3: 1 BAR's steps on its
    // bar lines, not on multiples of 3).
    struct Case {
        std::uint32_t meter;
        int division;
        ClipTick first; // the note's start (to the clip's end)
        std::vector<std::size_t> beats; // where the steps of a pass fall
    };
    const std::vector<Case> cases{
        {4, ArpMidiEffect::bar_division, 0, {0, 4}},
        {4, ArpMidiEffect::half_division, 0, {0, 2, 4, 6}},
        {3, ArpMidiEffect::bar_division, 0, {0, 3}},
        {3, ArpMidiEffect::half_division, 0, {0, 2, 4}},
        {3, ArpMidiEffect::bar_division, 960, {3}}, // from beat 1: the next bar line
    };
    for (const Case& c : cases) {
        CAPTURE(c.meter, c.division, c.first);
        Rig r(speech_zone16());
        r.render(beat);
        REQUIRE(r.engine.push_command(Command::make_set_beats_per_bar(c.meter)));
        r.render(2 * bar);
        REQUIRE(r.engine.beats_per_bar() == c.meter);
        REQUIRE(r.engine.set_track_midi_fx(0, 0, MidiFxType::arp));
        REQUIRE(r.engine.set_track_midi_fx_param(0, 0, ArpMidiEffect::division, static_cast<float>(c.division)));
        ClipContents clip;
        clip.beats = 2 * c.meter;
        const auto end = static_cast<ClipTick>(960 * clip.beats);
        clip.notes.push_back(note(c.first, end - c.first));
        const ClipId id = r.engine.clip_store().create(clip);
        const std::size_t at = r.start(id);
        const std::size_t pass = clip.beats * beat;
        r.render(2 * pass + beat);
        for (std::size_t p = 0; p < 2; ++p) {
            CAPTURE(p);
            std::vector<std::size_t> frames;
            Said sung;
            for (const auto& s : r.started) {
                const auto d = s.at - static_cast<std::int64_t>(at + p * pass);
                if (d >= 0 && d < static_cast<std::int64_t>(pass)) {
                    frames.push_back(static_cast<std::size_t>(d));
                    sung.push_back(s.syllable);
                }
            }
            std::vector<std::size_t> want_frames;
            Said want;
            for (std::size_t i = 0; i < c.beats.size(); ++i) {
                want_frames.push_back(c.beats[i] * beat);
                want.push_back(static_cast<int>(i));
            }
            CHECK(frames == want_frames);
            CHECK(sung == want);
        }
    }
}

TEST_CASE("speech clips: two ARPs (steps not counted ahead) count on in the pass, from the first at its start",
          "[speech][engine][clips][midi-fx]")
{
    Rig r(speech_zone16());
    REQUIRE(r.engine.set_track_midi_fx(0, 0, MidiFxType::arp));
    REQUIRE(r.engine.set_track_midi_fx(0, 1, MidiFxType::arp));
    const std::size_t at = r.start(r.engine.clip_store().create(beat_notes()));
    r.render(2 * bar + beat);
    CHECK(r.steps_sung(at, 16) == arp_bar());
    CHECK(r.steps_sung(at + bar, 16) == arp_bar());
}

TEST_CASE("speech clips: a CHORD's notes share; ARP then CHORD: each step's chord shares the step's syllable; "
          "CHORD then ARP: each step the next",
          "[speech][engine][clips][midi-fx]")
{
    const auto run = [](std::initializer_list<MidiFxType> chain, std::vector<int>& notes) {
        Rig r(speech_zone16());
        std::size_t slot = 0;
        for (const MidiFxType t : chain) {
            REQUIRE(r.engine.set_track_midi_fx(0, slot++, t));
        }
        const std::size_t at = r.start(r.engine.clip_store().create(beat_notes()));
        r.render(bar + beat);
        return r.steps_sung(at, 16, &notes);
    };
    std::vector<int> notes;
    // CHORD alone (MAJ): three notes on each beat, the note's syllable.
    Said beats(16, -1);
    for (int b = 0; b < 4; ++b) {
        beats[static_cast<std::size_t>(4 * b)] = b;
    }
    CHECK(run({MidiFxType::chord}, notes) == beats);
    CHECK(notes[0] == 3);
    CHECK(notes[12] == 3);
    // ARP then CHORD: a chord on each step, all three saying the step's syllable.
    CHECK(run({MidiFxType::arp, MidiFxType::chord}, notes) == arp_bar());
    CHECK(std::all_of(notes.begin(), notes.end(), [](int n) { return n == 3; }));
    // CHORD then ARP: the ARP steps through the chord, each step the next.
    CHECK(run({MidiFxType::chord, MidiFxType::arp}, notes) == arp_bar());
    CHECK(std::all_of(notes.begin(), notes.end(), [](int n) { return n == 1; }));
}

TEST_CASE("speech live: an ARP's steps go on with the live count", "[speech][engine][midi-fx]")
{
    Rig r(speech_zone16());
    REQUIRE(r.engine.set_track_midi_fx(0, 0, MidiFxType::arp));
    const auto sung_from = [&](std::size_t from) {
        Said s;
        for (const auto& v : r.started) {
            if (v.at >= static_cast<std::int64_t>(from)) {
                s.push_back(v.syllable);
            }
        }
        return s;
    };
    r.block = 120; // keys pressed on the 1/16 grid (6000 frames)
    r.render_to(beat);
    std::size_t from = r.out.size();
    r.press(60);
    r.render(beat - 1000); // 4 steps
    r.let_go(60);
    r.render(beat + 1000); // back on the grid
    CHECK(sung_from(from) == Said{0, 1, 2, 3});
    // The next key goes on after the last step; its steps from there.
    from = r.out.size();
    r.press(60);
    r.render(beat / 2 - 1000); // 2 steps
    r.let_go(60);
    r.render(beat + 1000);
    CHECK(sung_from(from) == Said{4, 5});
    // PANIC: from the first again.
    REQUIRE(r.engine.panic());
    r.render(6000);
    from = r.out.size();
    r.press(60);
    r.render(beat / 2 - 1000);
    r.let_go(60);
    r.render(beat);
    CHECK(sung_from(from) == Said{0, 1});
}

TEST_CASE("speech clips: each clip says its own TEXT, none the default; one not ready is silent and reported",
          "[speech][engine][clips]")
{
    Rig r(speech_zone(SpeechWords::syllables, {{"other", tone_speech(3, 1000.0)}}));
    auto& store = r.engine.clip_store();
    const ClipId plain = store.create(eighths(4, 2));
    const ClipId other = store.create(eighths(4, 2, "other"));
    const ClipId later = store.create(eighths(4, 2, "later"));
    SceneContents scene;
    scene.slots = {later};
    REQUIRE(r.engine.create_scene(scene) != no_scene);

    const auto launch = [&](ClipId id) {
        const std::size_t at = r.start(id);
        r.render(2 * beat);
        return at;
    };
    CHECK(r.eighths_said(launch(plain), 4) == Said{0, 1, 2, 3});
    CHECK(r.eighths_said(launch(other), 4, 1000.0) == Said{0, 1, 2, 0});
    CHECK(r.eighths_said(launch(later), 4) == Said{-1, -1, -1, -1});

    const auto missing = r.engine.missing_speech();
    REQUIRE(missing.size() == 1);
    CHECK(missing[0] == SpeechRequest{"classic", "en-us", 175, "later"});
    const std::uint64_t revision = r.engine.set_revision();
    CHECK(r.engine.add_speech(missing[0], tone_speech(2, 600.0)) == 1);
    CHECK(r.engine.set_revision() == revision); // not a change of the set
    CHECK(r.engine.missing_speech().empty());
    CHECK(r.eighths_said(launch(later), 4, 600.0) == Said{0, 1, 0, 1});
    CHECK(r.eighths_said(launch(other), 4, 1000.0) == Said{0, 1, 2, 0}); // kept

    // Nothing asks for it: not taken. Nor in another voice.
    CHECK(r.engine.add_speech({"classic", "en-us", 175, "unknown"}, tone_speech(1)) == 0);
    CHECK(r.engine.add_speech({"classic", "es", 175, "later"}, tone_speech(1)) == 0);

    // Another rate: everything is asked for again (and the clip still playing).
    SamplerZone z = *r.engine.track_zone(0);
    SpeechSettings s = z.speech->settings();
    s.words_per_minute = 220;
    z.speech = SpeechSound::with_settings(z.speech, s);
    r.engine.publish(0, snapshot(z));
    CHECK(r.engine.missing_speech().size() == 3); // the default, "later" in the scene, "other" playing
}

TEST_CASE("speech: a new text in a sound keeps the renders there are", "[speech][engine]")
{
    Rig r(speech_zone());
    SamplerZone z;
    z.amp = pun::test::instant_envelope();
    z.speech = SpeechSound::make(speech_settings("new")); // the UI needn't carry the renders
    r.engine.publish(0, snapshot(z));
    REQUIRE(r.engine.missing_speech().size() == 1);
    CHECK(r.engine.missing_speech()[0].text == "new");
    CHECK(r.engine.track_zone(0)->speech->render_of("default") != nullptr);
    // Another track with that text takes the render from this one.
    z.speech = SpeechSound::make(speech_settings("default"));
    r.engine.publish(1, snapshot(z));
    CHECK(r.engine.missing_speech().size() == 1);
    // SPEECH wins over a sample, an oscillator over SPEECH.
    z.sample = pun::test::dc_sample(0.5f, 100);
    z.source = z.sample;
    r.engine.publish(1, snapshot(z));
    CHECK(r.engine.track_zone(1)->sample == nullptr);
    z.osc.wave = OscWave::sine;
    r.engine.publish(1, snapshot(z));
    CHECK(r.engine.track_zone(1)->speech == nullptr);
}

TEST_CASE("speech live: the next syllable per note, chords together, from the first after PLAY, a launch and PANIC",
          "[speech][engine]")
{
    Rig r(speech_zone(SpeechWords::syllables, {{"other", tone_speech(3, 1000.0)}}));
    const auto play_key = [&] {
        const std::size_t at = r.out.size();
        r.press(60);
        r.render(8000);
        r.let_go(60);
        r.render(8000);
        return at;
    };
    CHECK(r.said(play_key()) == 0);
    CHECK(r.said(play_key()) == 1);
    // Two keys 10 ms apart: one syllable.
    const std::size_t at = r.out.size();
    r.press(60);
    r.render(480);
    r.press(72);
    r.render(8000);
    CHECK(r.said(at) == 2);
    r.let_go(60);
    r.let_go(72);
    r.render(8000);
    CHECK(r.said(play_key()) == 3);
    CHECK(r.said(play_key()) == 0); // wraps
    CHECK(r.said(play_key()) == 1);
    REQUIRE(r.engine.panic());
    r.render(4800);
    CHECK(r.said(play_key()) == 0);
    CHECK(r.said(play_key()) == 1);
    r.play_now();
    CHECK(r.said(play_key()) == 0);

    // With a clip playing: its text, from the first; another launch restarts it.
    ClipContents quiet;
    quiet.beats = 4;
    quiet.text = "other";
    const ClipId id = r.engine.clip_store().create(quiet);
    REQUIRE(r.engine.launch_clip(0, id, LaunchQuantize::immediate));
    r.render(256);
    CHECK(r.said(play_key(), 1000.0) == 0);
    CHECK(r.said(play_key(), 1000.0) == 1);
    REQUIRE(r.engine.launch_clip(0, id, LaunchQuantize::immediate));
    r.render(256);
    CHECK(r.said(play_key(), 1000.0) == 0);
}

TEST_CASE("speech: the output doesn't depend on the block size", "[speech][engine][determinism]")
{
    const auto run = [](std::uint32_t block) {
        SamplerZone z = speech_zone();
        z.b.speech = SpeechSound::make(speech_settings("b", SpeechWords::phrase), {{"b", tone_speech(3, 900.0)}});
        z.balance = 0.5f;
        z.amp.release_seconds = 0.05;
        z.fm.ratio = 2.0;
        z.fm.amount = 0.5;
        Rig r(z);
        r.block = block;
        ClipContents c = eighths(7, 4);
        c.notes[2].pitch = 67;
        c.notes[4].length = 60;
        c.notes[5].length = 1200;
        REQUIRE(r.engine.launch_clip(0, r.engine.clip_store().create(c), LaunchQuantize::immediate));
        r.play();
        r.render_to(2 * bar);
        return r.out;
    };
    const auto reference = run(512);
    CHECK(pun::test::peak(reference) > 0.1);
    CHECK((run(128) == reference));
    CHECK((run(37) == reference));
}

TEST_CASE("speech: HEAR says the clip's words", "[speech][engine][hear]")
{
    Rig r(speech_zone(SpeechWords::syllables, {{"other", tone_speech(3, 1000.0)}}));
    REQUIRE(r.engine.start_hear(0, r.engine.clip_store().create(eighths(4, 2, "other"))));
    r.render_to(4 * beat);
    CHECK(r.eighths_said(0, 8, 1000.0) == Said{0, 1, 2, 0, 0, 1, 2, 0});
}

TEST_CASE("speech: duplicate track, captured sets and the export carry it", "[speech][engine][export]")
{
    Rig r(speech_zone(SpeechWords::syllables, {{"other", tone_speech(3, 1000.0)}, {"unused", tone_speech(1)}}));
    const ClipId id = r.engine.clip_store().create(eighths(4, 2, "other"));
    SceneContents scene;
    scene.slots = {id};
    scene.beats = 4;
    const SceneId s = r.engine.create_scene(scene);
    REQUIRE(r.engine.append_chain_step(s, 0, 1));

    REQUIRE(r.engine.duplicate_track(0, 1).ok);
    CHECK(r.engine.capture_track(1).a.speech_renders.size() == 2); // not the unused one
    CHECK(r.engine.missing_speech().empty());

    SetState set = r.engine.capture_set();
    REQUIRE(set.tracks.size() >= 2);
    REQUIRE(set.clips.size() == 2);
    CHECK(set.clips[1].contents.text == "other");
    CHECK(set.tracks[0].a.speech.on);
    CHECK(set.tracks[0].a.speech_renders.size() == 2);
    CHECK(missing_speech(set).empty());

    // Opened in another engine it is the same; giving back what is there changes nothing.
    Rig o{SamplerZone{}};
    REQUIRE(o.engine.restore_set(set));
    CHECK((o.engine.capture_set() == set));
    const auto serial = o.engine.track_zone_serial(0);
    (void)o.engine.restore_track(0, set.tracks[0]);
    CHECK(o.engine.track_zone_serial(0) == serial);

    struct Sink final : ExportSink {
        std::vector<float> left;
        bool write(const ExportBlock& block) override
        {
            left.insert(left.end(), block.master.left, block.master.left + block.frames);
            return true;
        }
    } sink;
    set.channels[1].mute = true;
    ExportSettings settings;
    settings.range = ExportRange::song();
    ExportRender exporter(set, settings);
    REQUIRE(exporter.run(sink).status == ExportStatus::done);
    r.out = sink.left;
    r.out.resize(std::max(r.out.size(), bar), 0.0f);
    CHECK(r.eighths_said(0, 8, 1000.0) == Said{0, 1, 2, 0, 0, 1, 2, 0});
}

TEST_CASE("speech: a program makes a set, gives it what is missing, and it plays", "[speech][engine]")
{
    SetState made;
    made.tracks.resize(1);
    made.tracks[0].a.speech = speech_settings("hello");
    made.clips.push_back({7, eighths(4, 2, "world"), false});
    SceneContents scene;
    scene.slots = {7};
    made.scenes.push_back({1, scene});
    clamp_set_state(made);
    const auto missing = missing_speech(made);
    REQUIRE(missing.size() == 2);
    CHECK(missing[0].text == "hello");
    CHECK(missing[1].text == "world");
    CHECK(add_speech(made, missing[0], tone_speech(2)) == 1);
    CHECK(add_speech(made, missing[1], tone_speech(2, 600.0)) == 1);
    CHECK(add_speech(made, {"classic", "en-us", 175, "nobody's"}, tone_speech(2)) == 0);
    CHECK(missing_speech(made).empty());

    Rig m{SamplerZone{}};
    REQUIRE(m.engine.restore_set(made));
    const std::size_t at = m.start(7);
    m.render(2 * beat);
    CHECK(m.eighths_said(at, 4, 600.0) == Said{0, 1, 0, 1});
    // Another text: the old render isn't asked for, nor captured.
    CHECK(m.engine.capture_set().tracks[0].a.speech_renders.size() == 2);
    REQUIRE(m.engine.clip_store().update(7, eighths(4, 2)));
    CHECK(m.engine.capture_set().tracks[0].a.speech_renders.size() == 1);
    // The text back (an undo): its render is still there.
    REQUIRE(m.engine.clip_store().update(7, eighths(4, 2, "world")));
    CHECK(m.engine.missing_speech().empty());
}

TEST_CASE("speech: playing, adding speech and PANIC don't allocate or lock on the audio thread",
          "[speech][engine][realtime][rt-guard]")
{
    if constexpr (audio_thread_guard_enabled) {
        pun::test::ViolationLog log;
        EngineConfig config = manual_config();
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.prepare(rate, 512);
        engine.publish(0, snapshot(speech_zone()));
        engine.publish(1, snapshot(speech_zone(SpeechWords::phrase)));
        REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::arp)); // issue #410: its steps' syllables
        REQUIRE(engine.set_track_midi_fx(0, 1, MidiFxType::chord));
        // Issue #424: a clip's steps counted from its position (track 0) and
        // counted on (track 1: two ARPs, with LATCH).
        REQUIRE(engine.set_track_midi_fx(1, 0, MidiFxType::arp));
        REQUIRE(engine.set_track_midi_fx(1, 1, MidiFxType::arp));
        REQUIRE(engine.set_track_midi_fx_param(1, 0, ArpMidiEffect::latch, 1.0f));
        const ClipId a = engine.clip_store().create(eighths(8, 4));
        const ClipId b = engine.clip_store().create(eighths(7, 4, "late"));
        REQUIRE(engine.push_command(Command::make_transport(TransportAction::start)));
        std::vector<float> left(512);
        std::vector<float> right(512);
        for (int round = 0; round < 60; ++round) {
            if (round % 10 == 0) {
                REQUIRE(engine.launch_clip(0, round % 20 == 0 ? a : b, LaunchQuantize::immediate));
                REQUIRE(engine.launch_clip(1, round % 20 == 0 ? b : a, LaunchQuantize::immediate));
            }
            if (round == 25) {
                CHECK(engine.add_speech({"classic", "en-us", 175, "late"}, tone_speech(3)) == 2);
            }
            if (round == 45) {
                REQUIRE(engine.panic());
            }
            REQUIRE(engine.push_command(round % 2 == 0 ? Command::make_note_on(64, 0.8f) : Command::make_note_off(64)));
            for (int i = 0; i < 8; ++i) {
                float* outputs[2] = {left.data(), right.data()};
                engine.render(outputs, 2, 512);
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        }
        CHECK(log.total() == 0);
    }
}
