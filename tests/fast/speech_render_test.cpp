// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The speech library and the engine together (issue #350, ADR 0374): a set
// with a SPEECH sound and a clip's TEXT, its missing speech rendered for real,
// exported: each note sounds, held notes too; GLIDE on a real voice (issue #411).

#include "support/signal_analysis.hpp"
#include "support/test_samples.hpp"
#include "support/test_speech.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/export_render.hpp>
#include <pun/engine/midi_fx.hpp>
#include <pun/engine/voice_pool.hpp>
#include <pun/speech/render_set.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

using Catch::Approx;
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

SamplerZone zone_of(std::shared_ptr<const SpeechAudio> speech)
{
    SamplerZone zone;
    zone.speech = SpeechSound::make(pun::test::speech_settings("x"), {{"x", std::move(speech)}});
    zone.amp = AmpEnvelopeSettings{0.0, 0.0, 1.0f, 0.0};
    zone.speech_controls.correct_ms = 0.0; // hard on the note (a new sound's 40 ms, issue #405, lets it move)
    return zone;
}

// A syllable held on a note, `frames` of it at 48 kHz.
std::vector<float> sung(const SamplerZone& zone, std::uint32_t syllable, int key, std::int64_t frames = 28800)
{
    VoicePool pool{4, 4, 1};
    pool.prepare(48000.0);
    pool.set_balance(zone);
    pool.set_envelope(zone);
    std::vector<float> left(64);
    std::vector<float> right(64);
    std::vector<float> out;
    REQUIRE(pool.note_on(0, zone, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(key), 1.0f, 0,
                         SpeechNote{0, syllable}) == KeySource::speech);
    for (std::int64_t at = 0; at < frames; at += 64) {
        std::fill(left.begin(), left.end(), 0.0f);
        pool.render(left.data(), right.data(), 64, at);
        out.insert(out.end(), left.begin(), left.end());
    }
    return out;
}

// How well a sung note is on its key.
struct Tuned {
    double cents = 0.0;   // off it: the strongest of the first harmonics
    double on = 0.0;      // the energy on the harmonics
    double between = 0.0; // halfway between them: an octave down, or no pitch
    double rms = 0.0;
};

Tuned tuned(std::span<const float> v, int key)
{
    Tuned t;
    const double hz = osc_frequency(key);
    int strongest = 1;
    for (int h = 1; h * hz < 6000.0; ++h) {
        const double m = pun::test::dft_magnitude(v, 48000.0, h * hz);
        const double off = pun::test::dft_magnitude(v, 48000.0, (h - 0.5) * hz);
        t.on += m * m;
        t.between += off * off;
        if (h <= 4 && m > pun::test::dft_magnitude(v, 48000.0, strongest * hz)) {
            strongest = h;
        }
    }
    const double heard = pun::test::peak_frequency(v, 48000.0, strongest * hz * 0.97, strongest * hz * 1.03);
    t.cents = pun::test::cents_between(heard, strongest * hz);
    t.rms = pun::test::rms(v);
    return t;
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

TEST_CASE("speech render: TUNE sings the library's voice on the note, from C2 to C5", "[speech][tune]")
{
    const auto r = pun::speech::render({"classic", "en-us", 175, "mirrors sing of silver and the quiet water"});
    REQUIRE(r.ok());
    REQUIRE_FALSE(r.speech->pitch().empty());
    const SamplerZone zone = zone_of(r.speech);
    for (std::size_t s = 0; s < r.speech->syllables().size(); ++s) {
        for (const int key : {48, 55, 62, 69, 76, 84}) {
            CAPTURE(r.speech->syllables()[s].text, s, key);
            const auto out = sung(zone, static_cast<std::uint32_t>(s), key, 52800); // held, 1.1 s
            // The strongest of the first harmonics is where it should be, and
            // nothing sounds an octave down.
            const Tuned t = tuned(std::span<const float>(out).subspan(28800, 24000), key);
            CHECK(std::abs(t.cents) < 3.0);
            CHECK(t.between < t.on * 0.02);
            CHECK(t.rms > 0.02);
        }
    }
}

TEST_CASE("speech render: a new SPEECH sound starts on a feminine voice; a voice nobody has is an error", "[speech]")
{
    const auto voices = pun::speech::voices();
    const auto found = std::ranges::find(voices, std::string(SpeechSettings{}.voice), &pun::speech::Voice::id);
    REQUIRE(found != voices.end());
    CHECK(found->kind == pun::speech::VoiceKind::feminine);

    SetState s = singing_set();
    s.tracks[0].a.speech.voice = "classic/nobody";
    const auto failed = pun::speech::render_missing(s);
    REQUIRE(failed.size() == 2);
    CHECK(failed[0].error.find("classic/nobody") != std::string::npos);

    // Another voice: its texts are rendered again.
    s = singing_set();
    CHECK(pun::speech::render_missing(s).empty());
    const auto before = s.tracks[0].a.speech_renders;
    s.tracks[0].a.speech.voice = "classic/amber";
    const auto sound = SpeechSound::with_settings(SpeechSound::make(singing_set().tracks[0].a.speech, before),
                                                  s.tracks[0].a.speech);
    CHECK(sound->renders().empty());
}

TEST_CASE("speech render: the feminine voices are higher, in pitch and in their formants", "[speech]")
{
    constexpr std::array<const char*, 5> kana{"か", "き", "く", "け", "こ"};
    struct Heard {
        double pitch = 0.0;
        // Round the first formant, the middle of each vowel's sound, in Hz:
        // all sung on one note, so only the voice differs.
        std::array<double, 5> formant{};
    };
    const auto hear = [&](const std::string& voice) {
        Heard out;
        for (std::size_t k = 0; k < kana.size(); ++k) {
            const auto r = pun::speech::render({voice, "ja", 120, kana[k]});
            REQUIRE(r.ok());
            const auto note = sung(zone_of(r.speech), 0, 48);
            const auto v = std::span<const float>(note).subspan(14400, 12000);
            double sum = 0.0;
            for (int h = 2; h * osc_frequency(48) < 1300.0; ++h) {
                const double hz = h * osc_frequency(48);
                const double m = pun::test::dft_magnitude(v, 48000.0, hz);
                sum += m * m;
                out.formant[k] += m * m * hz;
            }
            REQUIRE(sum > 0.0);
            out.formant[k] /= sum;
        }
        const auto r = pun::speech::render({voice, "ja", 150, "よるの そらに ほしが ひかる"});
        REQUIRE(r.ok());
        out.pitch = r.speech->pitch().middle(-1);
        return out;
    };
    const Heard plain = hear("classic");
    for (const pun::speech::Voice& voice : pun::speech::voices()) {
        if (voice.kind != pun::speech::VoiceKind::feminine) {
            continue;
        }
        const Heard heard = hear(voice.id);
        double higher = 0.0;
        for (std::size_t k = 0; k < kana.size(); ++k) {
            higher += heard.formant[k] / plain.formant[k] / 5.0;
        }
        CAPTURE(voice.id, plain.pitch, heard.pitch, higher);
        CHECK(heard.pitch > plain.pitch + 6.0);
        CHECK(higher > 1.05);
    }
}

TEST_CASE("speech render: TUNE finds each voice's pitch, and sings it on the note", "[speech][tune]")
{
    struct Line {
        const char* language;
        const char* text;
    };
    for (const pun::speech::Voice& voice : pun::speech::voices()) {
        double breath_on = 0.0; // a whisper, at C4
        double breath_between = 0.0;
        for (const Line& line : {Line{"ja", "よるの らーん"}, Line{"en-us", "silver"}}) {
            const auto r = pun::speech::render({voice.id, line.language, 150, line.text});
            REQUIRE(r.ok());
            const SamplerZone zone = zone_of(r.speech);
            const auto syllables = r.speech->syllables();
            for (std::size_t s = 0; s < syllables.size(); ++s) {
                CAPTURE(voice.id, line.language, s, syllables[s].text);
                CHECK(r.speech->hold(s).on());
                if (voice.kind != pun::speech::VoiceKind::whisper) {
                    // No octave taken for another.
                    CHECK(std::abs(r.speech->pitch().middle(static_cast<std::int32_t>(s)) - r.speech->pitch().middle(-1)) < 7.0);
                }
                for (const int key : {57, 72}) {
                    CAPTURE(key);
                    const auto out = sung(zone, static_cast<std::uint32_t>(s), key, 22400);
                    const Tuned t = tuned(std::span<const float>(out).subspan(14400, 8000), key);
                    CHECK(t.rms > 0.01);
                    if (voice.kind == pun::speech::VoiceKind::whisper) {
                        breath_on += key == 72 ? t.on : 0.0;
                        breath_between += key == 72 ? t.between : 0.0;
                    } else {
                        CHECK(std::abs(t.cents) < 3.0);
                        CHECK(t.between < t.on * 0.03);
                    }
                }
            }
        }
        if (voice.kind == pun::speech::VoiceKind::whisper) {
            CHECK(breath_on > 2.0 * breath_between); // breath, but leaning on the note
        }
    }
}

namespace {

// How alike two sounds' bands rise and fall, over 0.4 s at a time, 0 to 1: 15
// bands from about 130 Hz to 5 kHz, every 10 ms (as STOI measures how well
// words are understood).
double follows(std::span<const float> a, std::span<const float> b)
{
    constexpr std::size_t bands = 15;
    constexpr std::size_t span = 40;
    const std::size_t rows = a.size() / 480;
    std::vector<double> levels[2];
    for (std::size_t k = 0; k < 2; ++k) {
        const SpeechBands found(*Sample::make_mono(48000.0, k == 0 ? a : b), {});
        for (std::size_t r = 0; r < rows; ++r) {
            float power[SpeechBands::count] = {};
            float hiss = 0.0f;
            found.add(static_cast<double>(r) * 480.0, 1.0f, power, hiss);
            for (std::size_t i = 0; i < bands; ++i) {
                double sum = 0.0;
                for (std::size_t j = 0; j < 4; ++j) {
                    sum += static_cast<double>(power[6 + 4 * i + j]);
                }
                levels[k].push_back(std::sqrt(sum));
            }
        }
    }
    double alike = 0.0;
    int count = 0;
    for (std::size_t r = 0; r + span <= rows; ++r) {
        for (std::size_t i = 0; i < bands; ++i) {
            double x = 0.0;
            double y = 0.0;
            double xx = 0.0;
            double yy = 0.0;
            double xy = 0.0;
            for (std::size_t t = r; t < r + span; ++t) {
                const double p = levels[0][t * bands + i];
                const double q = levels[1][t * bands + i];
                x += p;
                y += q;
                xx += p * p;
                yy += q * q;
                xy += p * q;
            }
            const double n = static_cast<double>(span);
            const double e = (xx - x * x / n) * (yy - y * y / n);
            alike += e > 0.0 ? (xy - x * y / n) / std::sqrt(e) : 0.0;
            ++count;
        }
    }
    return alike / count;
}

} // namespace

TEST_CASE("speech render: ROBOT says the library's words on the note", "[speech][robot]")
{
    const auto r = pun::speech::render({"classic", "en-us", 175, "mirrors sing of silver and the quiet water"});
    REQUIRE(r.ok());
    const auto play = [&](SpeechWords words, int key, double blend, std::uint32_t syllable, std::size_t frames) {
        SpeechSettings settings = pun::test::speech_settings("x", words);
        settings.mode = SpeechMode::robot;
        SamplerZone zone;
        zone.speech = SpeechSound::make(settings, {{"x", r.speech}});
        zone.speech_controls.blend = blend;
        zone.amp = AmpEnvelopeSettings{0.0, 0.0, 1.0f, 0.0};
        VoicePool pool{4, 4, 1};
        pool.prepare(48000.0);
        pool.set_balance(zone);
        pool.set_envelope(zone);
        REQUIRE(pool.note_on(0, zone, false, nullptr, nullptr, nullptr, static_cast<std::uint8_t>(key), 1.0f, 0,
                             SpeechNote{0, syllable}) == KeySource::speech);
        std::vector<float> out(frames);
        std::vector<float> right(frames);
        for (std::size_t at = 0; at < frames; at += 64) {
            pool.render(out.data() + at, right.data() + at, static_cast<std::uint32_t>(std::min<std::size_t>(64, frames - at)),
                        static_cast<std::int64_t>(at));
        }
        return out;
    };
    const Sample& said = r.speech->sample();
    const auto frames = static_cast<std::size_t>(static_cast<double>(said.frames()) / said.sample_rate() * 48000.0);
    const auto voice = play(SpeechWords::phrase, 60, 1.0, 0, frames);
    for (const int key : {36, 48, 55, 60}) {
        CAPTURE(key);
        const auto out = play(SpeechWords::phrase, key, 0.0, 0, frames);
        CHECK(follows(voice, out) > 0.87);
        CHECK(pun::test::rms(out) > 0.7 * pun::test::rms(voice));
        CHECK(pun::test::rms(out) < 1.1 * pun::test::rms(voice));
        CHECK(pun::test::peak(out) < 0.8);
    }
    // Held: each syllable on the note, and about as loud from C2 to C5.
    for (std::uint32_t s = 0; s < r.speech->syllables().size(); ++s) {
        double least = 1.0;
        double most = 0.0;
        for (const int key : {48, 60, 72, 84}) {
            CAPTURE(r.speech->syllables()[s].text, s, key);
            const auto out = play(SpeechWords::syllables, key, 0.0, s, 52800);
            const auto v = std::span<const float>(out).subspan(28800, 24000);
            const double hz = osc_frequency(key);
            int strongest = 1;
            double on = 0.0;
            double between = 0.0;
            for (int h = 1; h * hz < 6000.0; ++h) {
                const double m = pun::test::dft_magnitude(v, 48000.0, h * hz);
                const double off = pun::test::dft_magnitude(v, 48000.0, (h - 0.5) * hz);
                on += m * m;
                between += off * off;
                strongest = m > pun::test::dft_magnitude(v, 48000.0, strongest * hz) ? h : strongest;
            }
            const double heard = pun::test::peak_frequency(v, 48000.0, strongest * hz * 0.99, strongest * hz * 1.01);
            CHECK(std::abs(pun::test::cents_between(heard, strongest * hz)) < 1.0);
            CHECK(between < on * 0.001);
            const double level = pun::test::rms(v);
            least = std::min(least, level);
            most = std::max(most, level);
        }
        CAPTURE(s, least, most);
        CHECK(most < least * 2.24); // 7 dB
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

namespace {

// The F0 of `v` round [from, from + 1440) (30 ms at 48 kHz), from its
// normalised autocorrelation between 70 and 700 Hz: 0 where nothing is voiced.
double f0_at(const std::vector<float>& v, std::size_t from)
{
    constexpr std::size_t n = 1440;
    if (from + n + 700 > v.size()) {
        return 0.0;
    }
    const auto corr = [&](std::size_t lag) {
        double xy = 0.0;
        double xx = 0.0;
        double yy = 0.0;
        for (std::size_t i = from; i < from + n; ++i) {
            xy += static_cast<double>(v[i]) * v[i + lag];
            xx += static_cast<double>(v[i]) * v[i];
            yy += static_cast<double>(v[i + lag]) * v[i + lag];
        }
        return xx > 0.0 && yy > 0.0 ? xy / std::sqrt(xx * yy) : 0.0;
    };
    std::size_t best = 0;
    double most = 0.6;
    for (std::size_t lag = 68; lag <= 686; ++lag) {
        if (const double c = corr(lag); c > most) {
            most = c;
            best = lag;
        }
    }
    if (best == 0) {
        return 0.0;
    }
    // The shortest lag nearly as good as the best: not an octave down.
    for (std::size_t div = 4; div >= 2; --div) {
        const std::size_t lag = best / div;
        if (lag >= 68) {
            std::size_t near = lag;
            double c = corr(lag);
            for (std::size_t l = lag - 2; l <= lag + 2; ++l) {
                if (const double x = corr(l); x > c) {
                    c = x;
                    near = l;
                }
            }
            if (c > most * 0.92) {
                best = near;
                break;
            }
        }
    }
    const double a = corr(best - 1);
    const double b = corr(best);
    const double d = corr(best + 1);
    const double shift = (a - d) / (2.0 * (a - 2.0 * b + d));
    return 48000.0 / (static_cast<double>(best) + (std::isfinite(shift) ? std::clamp(shift, -0.5, 0.5) : 0.0));
}

} // namespace

TEST_CASE("speech render: GLIDE slides a legato note's voice from the last one's pitch, in TUNE and ROBOT",
          "[speech][tune][robot][glide]")
{
    // Issue #411: a CLASSIC voice on a GLIDE track, "sing" held on G3, then
    // "to" on D4 (a 5th up) with G3 still down. "to" begins with a "t": the
    // slide waits at G3 for its vowel, then is heard going up over TIME.
    const auto r = pun::speech::render({"classic", "en-us", 175, "sing to me"});
    REQUIRE(r.ok());
    REQUIRE(r.speech->syllables().size() == 3);
    const SpeechSyllable& to = r.speech->syllables()[1];
    const auto voiced = std::ranges::find_if(r.speech->pitch().voiced(),
                                             [&](const SpeechPitch::Voiced& v) { return v.to > static_cast<double>(to.start); });
    REQUIRE(voiced != r.speech->pitch().voiced().end());
    const double speech_rate = r.speech->sample().sample_rate();
    const double lead_ms = (voiced->from - static_cast<double>(to.start)) / speech_rate * 1000.0;
    CAPTURE(lead_ms);
    REQUIRE(lead_ms > 25.0); // the "t"
    constexpr double time_ms = 200.0;
    for (const SpeechMode mode : {SpeechMode::tune, SpeechMode::robot}) {
        CAPTURE(mode == SpeechMode::tune);
        SamplerZone zone;
        SpeechSettings s = pun::test::speech_settings("sing to me");
        s.mode = mode;
        zone.speech = SpeechSound::make(s, {{"sing to me", r.speech}});
        EngineConfig config = pun::test::manual_pitch_cache({}, 0);
        config.sound_shaper.background = false;
        config.key_analyzer.background = false;
        config.take_copier_background = false;
        Engine engine(config);
        engine.set_master_limit_on(false);
        engine.prepare(48000.0, 512);
        auto snapshot = std::make_unique<ProjectSnapshot>();
        snapshot->zone = zone; // CORRECT and the envelope at their defaults
        engine.publish(0, std::move(snapshot));
        REQUIRE(engine.set_track_midi_fx(0, 0, MidiFxType::glide));
        REQUIRE(engine.set_track_midi_fx_param(0, 0, GlideMidiEffect::time, static_cast<float>(time_ms)));
        std::vector<float> out;
        std::vector<float> left(128);
        std::vector<float> right(128);
        const auto run = [&](std::size_t frames) {
            for (std::size_t done = 0; done < frames; done += 128) {
                float* outputs[] = {left.data(), right.data()};
                engine.render(outputs, 2, 128);
                out.insert(out.end(), left.begin(), left.end());
                Event e{};
                while (engine.pop_event(e)) {
                }
            }
        };
        run(1024);
        REQUIRE(engine.push_command(Command::make_note_on(55, 1.0f, 0, 0)));
        run(48000);
        const std::size_t at = out.size();
        REQUIRE(engine.push_command(Command::make_note_on(62, 1.0f, 0, 0))); // 55 still down: legato
        run(128);
        REQUIRE(engine.push_command(Command::make_note_off(55, 0, 0)));
        run(48000);
        // The pitch heard round `ms` after the legato note, in semitones (a MIDI note).
        const auto heard = [&](double ms) {
            const double hz = f0_at(out, at + static_cast<std::size_t>((ms - 15.0) * 48.0));
            return hz > 0.0 ? 69.0 + 12.0 * std::log2(hz / 440.0) : 0.0;
        };
        // Where the vowel begins, still G3; then up through the notes between,
        // linear in semitones over TIME; then D4.
        CHECK(heard(lead_ms + 20.0) == Approx(55.0 + 7.0 * 20.0 / time_ms).margin(0.4));
        for (const double along : {0.25, 0.5, 0.75}) {
            CAPTURE(along);
            CHECK(heard(lead_ms + along * time_ms) == Approx(55.0 + 7.0 * along).margin(0.6));
        }
        for (double ms = lead_ms + time_ms + 40.0; ms < lead_ms + time_ms + 400.0; ms += 40.0) {
            CAPTURE(ms);
            CHECK(heard(ms) == Approx(62.0).margin(0.1));
        }
    }
}
