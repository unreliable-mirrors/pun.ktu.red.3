// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// WORLD's evaluation for MODE WORLD (issue #419, ADR 0433): how long the
// analysis takes and how much memory it keeps per second of speech, what a
// voice costs to synthesise, and the sing-lab line ("carry me home, through
// the falling light") sung through WORLD by a CLASSIC and a NEURAL voice,
// beside TUNE as it is today, with their F0 steadiness.
//
//   world_eval <out dir> <voices pack> <onnxruntime library> [classic|neural|all] [quality|mode]
//
// Writes world-<voice>.wav (WORLD: Harvest, 5 ms frames, the vowels voiced;
// flat pitch, the vowel's sounding part stretched over the note),
// world-<voice>-moving.wav (with a scoop, vibrato and drift), -dio / -10ms /
// -unfilled.wav (DIO; 10 ms frames; the vowels not voiced), tune-<voice>-A.wav
// (the engine's export, TUNE at its defaults) and report.txt. "quality"
// leaves the costs out; "mode" (issue #420) writes only the engine's export in
// MODE WORLD (world-mode-<voice>.wav, the voice kind's movement defaults;
// -still: none) beside TUNE's (tune-<voice>.wav). Release build only: the times are measured on this
// machine, the fastest of several runs.
//
//   world_eval <out dir> <voices folder> <onnxruntime library> japanese
//
// Issues #432, #433 (ADR 0454): Japanese phrases sung by the NEURAL voices
// Hi Fi Captain (female) and Tsukuyomi-chan from a voices folder with VOICES
// JAPANESE installed, in TUNE and WORLD: the weak notes and the long notes'
// level swing; see japanese().

#include <pun/engine/export_render.hpp>
#include <pun/engine/oscillator.hpp>
#include <pun/engine/sample.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/engine/speech_sound.hpp>
#include <pun/platform/voice_pack.hpp>
#include <pun/speech/japanese.hpp>
#include <pun/speech/render_set.hpp>
#include <pun/speech/speech.hpp>
#include <pun/ui/shape_controls.hpp>
#include <pun/world/world.hpp>

#include "world/codec.h"
#include "world/synthesisrealtime.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace w = pun::world;
using namespace pun::engine;

namespace {

constexpr double out_rate = 48000.0;
constexpr double bpm = 90.0;
constexpr double beat_s = 60.0 / bpm;
constexpr double lead_s = 0.6;
constexpr double total_s = lead_s + 16 * beat_s + 0.5;
constexpr double pi = std::numbers::pi;

const char* const lyric = "carry me home through the falling light";

struct Note {
    double beat;
    double beats;
    int key;
};
const std::vector<Note> melody = {
    {0.0, 0.5, 62}, {0.5, 0.5, 64}, {1.0, 1.0, 66}, {2.0, 1.75, 71}, {4.0, 1.0, 69},
    {5.0, 0.5, 66}, {5.5, 0.5, 64}, {6.0, 1.0, 62}, {7.0, 3.5, 69},
};

double note_t(std::size_t i) { return lead_s + melody[i].beat * beat_s; }
double note_len(std::size_t i) { return melody[i].beats * beat_s; }

using Audio = std::vector<float>;
using Clock = std::chrono::steady_clock;

double seconds_since(Clock::time_point t0)
{
    return std::chrono::duration<double>(Clock::now() - t0).count();
}

std::FILE* report = nullptr;
void say(const char* fmt, ...)
{
    std::va_list a;
    va_start(a, fmt);
    std::vprintf(fmt, a);
    va_end(a);
    va_start(a, fmt);
    std::vfprintf(report, fmt, a);
    va_end(a);
}

void write_wav(const fs::path& file, const Audio& a, double gain)
{
    std::ofstream o(file, std::ios::binary);
    const auto u32 = [&](std::uint32_t v) { o.write(reinterpret_cast<const char*>(&v), 4); };
    const auto u16 = [&](std::uint16_t v) { o.write(reinterpret_cast<const char*>(&v), 2); };
    const auto bytes = static_cast<std::uint32_t>(a.size() * 3);
    o.write("RIFF", 4);
    u32(36 + bytes);
    o.write("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(1);
    u32(48000);
    u32(48000 * 3);
    u16(3);
    u16(24);
    o.write("data", 4);
    u32(bytes);
    for (const float f : a) {
        const double v = std::clamp(static_cast<double>(f) * gain, -1.0, 1.0);
        const auto i = static_cast<std::int32_t>(std::lround(v * 8388607.0));
        const char b[3] = {static_cast<char>(i & 0xff), static_cast<char>((i >> 8) & 0xff),
                           static_cast<char>((i >> 16) & 0xff)};
        o.write(b, 3);
    }
}

// Windowed-sinc (Blackman, 32 zero crossings each side) resampling.
Audio resample(const Audio& x, double from, double to)
{
    const double ratio = to / from;
    const double cutoff = std::min(1.0, ratio) * 0.95;
    const auto n = static_cast<std::size_t>(static_cast<double>(x.size()) * ratio);
    constexpr int half = 32;
    const double span = half / cutoff;
    Audio y(n, 0.0f);
    for (std::size_t i = 0; i < n; ++i) {
        const double c = static_cast<double>(i) / ratio;
        const auto lo = static_cast<std::int64_t>(std::ceil(c - span));
        const auto hi = static_cast<std::int64_t>(std::floor(c + span));
        double s = 0.0;
        for (std::int64_t k = std::max<std::int64_t>(0, lo); k <= hi && k < static_cast<std::int64_t>(x.size()); ++k) {
            const double d = static_cast<double>(k) - c;
            const double u = d * cutoff;
            const double sinc = std::abs(u) < 1e-9 ? 1.0 : std::sin(pi * u) / (pi * u);
            const double wpos = (d + span) / (2.0 * span);
            const double win = 0.42 - 0.5 * std::cos(2 * pi * wpos) + 0.08 * std::cos(4 * pi * wpos);
            s += x[static_cast<std::size_t>(k)] * sinc * win * cutoff;
        }
        y[i] = static_cast<float>(s);
    }
    return y;
}

// ---------------------------------------------------------------- F0 (YIN, as sing-lab)

double yin(const Audio& x, double t, double sr = out_rate)
{
    const int W = static_cast<int>(1536 * sr / out_rate);
    const int tmin = static_cast<int>(sr / 1200.0);
    const int tmax = static_cast<int>(sr / 100.0);
    const auto c = static_cast<std::int64_t>(t * sr);
    const std::int64_t from = c - (W + tmax) / 2;
    if (from < 0 || from + W + tmax >= static_cast<std::int64_t>(x.size())) {
        return 0.0;
    }
    const float* p = x.data() + from;
    std::vector<double> d(static_cast<std::size_t>(tmax + 2), 0.0);
    for (int tau = 1; tau <= tmax + 1; ++tau) {
        double s = 0.0;
        for (int j = 0; j < W; ++j) {
            const double e = static_cast<double>(p[j]) - p[j + tau];
            s += e * e;
        }
        d[static_cast<std::size_t>(tau)] = s;
    }
    std::vector<double> cm(static_cast<std::size_t>(tmax + 2), 1.0);
    double run = 0.0;
    for (int tau = 1; tau <= tmax + 1; ++tau) {
        run += d[static_cast<std::size_t>(tau)];
        cm[static_cast<std::size_t>(tau)] = run > 0.0 ? d[static_cast<std::size_t>(tau)] * tau / run : 1.0;
    }
    int best = -1;
    for (int tau = tmin; tau <= tmax; ++tau) {
        if (cm[static_cast<std::size_t>(tau)] < 0.15) {
            while (tau + 1 <= tmax && cm[static_cast<std::size_t>(tau + 1)] < cm[static_cast<std::size_t>(tau)]) {
                ++tau;
            }
            best = tau;
            break;
        }
    }
    if (best < 0) {
        return 0.0;
    }
    const auto b = static_cast<std::size_t>(best);
    const double a = cm[b - 1], m = cm[b], cc = cm[b + 1];
    const double den = a - 2 * m + cc;
    const double shift = den != 0.0 ? 0.5 * (a - cc) / den : 0.0;
    return sr / (best + shift);
}

struct NoteStats {
    double mean = 0.0, sd = 0.0, jump = 0.0, attack = 0.0, voiced = 0.0;
};

NoteStats analyse_note(const Audio& x, double vowel_on, double vowel_off, int key)
{
    NoteStats s;
    const double hz = osc_frequency(key);
    const auto cents = [&](double f) {
        double c = 1200.0 * std::log2(f / hz);
        while (c > 900.0) {
            c -= 1200.0;
        }
        while (c < -900.0) {
            c += 1200.0;
        }
        return c;
    };
    std::vector<double> v;
    int frames = 0;
    double prev = 1e9;
    for (double t = vowel_on + 0.08; t < vowel_off - 0.05; t += 0.005) {
        ++frames;
        const double f = yin(x, t);
        if (f <= 0.0) {
            prev = 1e9;
            continue;
        }
        const double c = cents(f);
        if (prev < 1e8) {
            s.jump = std::max(s.jump, std::abs(c - prev));
        }
        prev = c;
        v.push_back(c);
    }
    s.voiced = frames > 0 ? static_cast<double>(v.size()) / frames : 0.0;
    if (!v.empty()) {
        double m = 0.0;
        for (const double c : v) {
            m += c;
        }
        m /= static_cast<double>(v.size());
        double q = 0.0;
        for (const double c : v) {
            q += (c - m) * (c - m);
        }
        s.mean = m;
        s.sd = std::sqrt(q / static_cast<double>(v.size()));
    }
    double a = 0.0;
    int n = 0;
    for (double t = vowel_on; t < vowel_on + 0.06; t += 0.005) {
        if (const double f = yin(x, t); f > 0.0) {
            a += cents(f);
            ++n;
        }
    }
    s.attack = n > 0 ? a / n : 0.0;
    return s;
}

// ---------------------------------------------------------------- the line through WORLD

struct Span {
    double on = 0.0, vowel_on = 0.0, vowel_off = 0.0, off = 0.0; // output seconds
};

struct Sung {
    Audio audio; // 48 kHz
    std::vector<Span> spans;
};

// One Voice per note: the onset at its spoken speed from the note-on, the
// vowel stretched (or squeezed) to end where the coda must start for the coda
// to end at the note-off, the coda at its spoken speed. `moving` adds a 50 ms
// slide from the last note (a 60-cent scoop up on a phrase's first note), a
// vibrato (5.5 Hz, +-35 cents, from 250 ms into the vowel, faded in over
// 300 ms, on vowels over 400 ms) and a slow drift, as sing-lab's B and C.
Sung sing_world(const SpeechAudio& sp, const w::VoiceData& data, int transpose, bool moving)
{
    const double r = data.sample_rate;
    const double fps = 1000.0 / data.frame_period_ms; // analysis frames per second
    const auto n = static_cast<std::size_t>(total_s * r);
    Audio mix(n, 0.0f);
    std::vector<Span> spans;
    w::Voice voice(data.fft_size);
    constexpr int block = 32;
    for (std::size_t i = 0; i < melody.size(); ++i) {
        const SpeechSyllable& y = sp.syllables()[i];
        // Only the vowel's sounding part is stretched: its 5 ms windows within
        // 25 dB of its loudest (the marks can hold a fade, or the silence
        // before a k, t or p); the rest plays at its spoken speed.
        std::int64_t vs = y.vowel_start;
        std::int64_t ve = y.vowel_end;
        {
            const float* x = sp.sample().channel(0);
            const auto win = static_cast<std::int64_t>(0.005 * r);
            std::vector<double> level;
            for (std::int64_t a = y.vowel_start; a + win <= y.vowel_end; a += win) {
                double s = 0.0;
                for (std::int64_t f = a; f < a + win; ++f) {
                    s += static_cast<double>(x[f]) * x[f];
                }
                level.push_back(s);
            }
            if (!level.empty()) {
                const double floor = *std::ranges::max_element(level) * std::pow(10.0, -2.5);
                std::size_t first = 0;
                std::size_t last = level.size();
                while (first + 1 < last && level[first] < floor) {
                    ++first;
                }
                while (last > first + 1 && level[last - 1] < floor) {
                    --last;
                }
                vs = y.vowel_start + static_cast<std::int64_t>(first) * win;
                ve = std::min<std::int64_t>(y.vowel_end, y.vowel_start + static_cast<std::int64_t>(last) * win);
            }
        }
        const double onset = static_cast<double>(vs - y.start) / r;
        const double vowel = static_cast<double>(ve - vs) / r;
        const double coda = static_cast<double>(y.end - ve) / r;
        const double on = note_t(i);
        const double len = note_len(i);
        const double vowel_out = std::max(std::min(vowel, 0.04), len - onset - coda);
        Span s{on, on + onset, on + onset + vowel_out, on + onset + vowel_out + coda};
        spans.push_back(s);
        const double hz = osc_frequency(melody[i].key + transpose);
        const double from_cents =
            i == 0 || i == 4 ? -60.0 : 100.0 * (melody[i - 1].key - melody[i].key);
        const bool vib = moving && vowel_out > 0.4;
        const double vib_from = s.vowel_on + 0.25;
        const auto pitch_at = [&](double t) {
            double c = 0.0;
            if (moving) {
                double u = std::clamp((t - std::max(s.on, s.vowel_on - 0.03)) / 0.05, 0.0, 1.0);
                u = u * u * (3 - 2 * u);
                c += from_cents * (1.0 - u);
                double depth = 0.0;
                if (vib && t > vib_from) {
                    depth = std::min(1.0, (t - vib_from) / 0.3);
                    depth = depth * depth * (3 - 2 * depth);
                }
                c += 35.0 * depth * std::sin(2 * pi * 5.5 * std::max(0.0, t - vib_from));
                c += 4.0 * (0.6 * std::sin(2 * pi * 0.37 * t + 1.3) + 0.4 * std::sin(2 * pi * 0.83 * t + 0.4));
            }
            return hz * std::exp2(c / 1200.0);
        };
        // Source seconds for an output time.
        const double s_start = static_cast<double>(y.start) / r;
        const auto source_at = [&](double t) {
            if (t < s.vowel_on) {
                return s_start + (t - s.on);
            }
            if (t < s.vowel_off) {
                return s_start + onset + (t - s.vowel_on) / vowel_out * vowel;
            }
            return s_start + onset + vowel + (t - s.vowel_off);
        };
        const auto first = static_cast<std::int64_t>(s.on * r) - w::Voice::lead;
        const auto last = static_cast<std::int64_t>((s.off + 0.06) * r);
        voice.start(&data, 100 + i);
        Audio note(static_cast<std::size_t>(last - first), 0.0f);
        for (std::int64_t at = first; at < last; at += block) {
            const double t0 = static_cast<double>(at + w::Voice::lead) / r;
            const double t1 = t0 + block / r;
            voice.render(note.data() + (at - first), static_cast<int>(std::min<std::int64_t>(block, last - at)),
                         std::min(source_at(t0), static_cast<double>(y.end) / r) * fps,
                         std::min(source_at(t1), static_cast<double>(y.end) / r) * fps, pitch_at(t0), pitch_at(t1));
        }
        // 5 ms in, 15 ms out (after the coda's end).
        for (std::size_t f = 0; f < note.size(); ++f) {
            const double t = static_cast<double>(first + static_cast<std::int64_t>(f)) / r;
            double g = std::clamp((t - s.on + 0.005) / 0.005, 0.0, 1.0);
            g *= std::clamp(1.0 - (t - s.off) / 0.015, 0.0, 1.0);
            const auto to = static_cast<std::size_t>(first) + f;
            if (to < mix.size()) {
                mix[to] += static_cast<float>(note[f] * g);
            }
        }
    }
    return {resample(mix, r, out_rate), spans};
}

// ---------------------------------------------------------------- measures

struct Timed {
    double seconds = 0.0;
    int runs = 0;
};

template <typename F>
Timed time_it(F&& f, double at_least = 0.5)
{
    // The fastest of the runs (at least 5, for at least `at_least` seconds):
    // other programs on the machine only ever make a run slower.
    Timed t;
    t.seconds = 1e300;
    const auto t0 = Clock::now();
    do {
        const auto r0 = Clock::now();
        f();
        t.seconds = std::min(t.seconds, seconds_since(r0));
        ++t.runs;
    } while (t.runs < 5 || seconds_since(t0) < at_least);
    return t;
}

void measure_analysis(const Audio& speech, double rate, const char* name)
{
    const double secs = static_cast<double>(speech.size()) / rate;
    say("\n--- Analysis of %s: %.2f s of speech at %.0f Hz (one thread)\n", name, secs, rate);
    say("%-10s %6s %14s %14s %12s %12s %12s\n", "pitch", "frame", "analyse ms/s", "prepare ms/s", "kept KB/s",
        "double KB/s", "voice KB/s");
    for (const auto method : {w::PitchMethod::dio, w::PitchMethod::harvest}) {
        for (const double period : {5.0, 10.0}) {
            w::AnalysisOptions o;
            o.pitch = method;
            o.frame_period_ms = period;
            w::Analysis a;
            const Timed ta = time_it([&] { a = w::analyse(speech.data(), speech.size(), rate, o); }, 1.0);
            std::shared_ptr<const w::VoiceData> d;
            const Timed tp = time_it([&] { d = w::prepare(a); }, 0.3);
            const double frames = static_cast<double>(a.frames());
            const double native = frames * (8.0 + 2.0 * 8.0 * a.bins()); // WORLD's own doubles
            say("%-10s %4.0fms %14.1f %14.1f %12.0f %12.0f %12.0f\n",
                method == w::PitchMethod::dio ? "DIO+SM" : "Harvest", period, ta.seconds / secs * 1000.0,
                tp.seconds / secs * 1000.0, static_cast<double>(a.bytes()) / secs / 1024.0, native / secs / 1024.0,
                static_cast<double>(d->bytes()) / secs / 1024.0);
        }
    }
    // WORLD's codec: the envelope as N mel-cepstral numbers, the aperiodicity
    // in a few bands.
    w::Analysis a = w::analyse(speech.data(), speech.size(), rate, {});
    const int fs = static_cast<int>(rate);
    const int bins = a.bins();
    const auto frames = static_cast<int>(a.frames());
    std::vector<double> spd(a.envelope.begin(), a.envelope.end());
    std::vector<double> apd(a.aperiodicity.begin(), a.aperiodicity.end());
    std::vector<double*> sp_rows(a.frames()), ap_rows(a.frames());
    for (std::size_t f = 0; f < a.frames(); ++f) {
        sp_rows[f] = spd.data() + f * static_cast<std::size_t>(bins);
        ap_rows[f] = apd.data() + f * static_cast<std::size_t>(bins);
    }
    const int bands = GetNumberOfAperiodicities(fs);
    for (const int dims : {40, 60}) {
        std::vector<double> coded(a.frames() * static_cast<std::size_t>(dims));
        std::vector<double*> rows(a.frames());
        for (std::size_t f = 0; f < a.frames(); ++f) {
            rows[f] = coded.data() + f * static_cast<std::size_t>(dims);
        }
        const Timed tc = time_it([&] { CodeSpectralEnvelope(sp_rows.data(), frames, fs, a.fft_size, dims, rows.data()); }, 0.3);
        const Timed td = time_it([&] { DecodeSpectralEnvelope(rows.data(), frames, fs, a.fft_size, dims, sp_rows.data()); }, 0.3);
        const double per_frame = (dims + bands + 1) * 4.0; // floats: envelope, bands, F0
        say("coded (5 ms): envelope %d mel-cepstral + %d aperiodicity bands, floats: %.1f KB/s; code %.1f ms/s, "
            "decode %.1f ms/s of speech\n",
            dims, bands, per_frame * static_cast<double>(a.frames()) / secs / 1024.0, tc.seconds / secs * 1000.0,
            td.seconds / secs * 1000.0);
    }
}

// The real-time voice's cost: CPU seconds per second of output, one voice.
void measure_voice(const w::VoiceData& d, const char* name)
{
    say("\n--- Voice (pun::speech::world::Voice) at %.0f Hz, FFT %d, %s\n", d.sample_rate, d.fft_size, name);
    say("%6s %8s %14s %12s %12s\n", "block", "pitch", "CPU %/voice", "us/pulse", "voices@50%");
    const double fps = 1000.0 / d.frame_period_ms;
    const double length = static_cast<double>(d.frames()) / fps;
    const auto samples = static_cast<std::int64_t>(length * d.sample_rate);
    w::Voice voice(d.fft_size);
    std::vector<float> out(512);
    for (const int block : {64, 256, 512}) {
        for (const double hz : {110.0, 220.0, 440.0}) {
            std::uint64_t pulses = 0;
            const Timed t = time_it([&] {
                voice.start(&d, 1);
                for (std::int64_t at = 0; at + block <= samples; at += block) {
                    const double p0 = static_cast<double>(at) / d.sample_rate * fps;
                    voice.render(out.data(), block, p0, p0 + block / d.sample_rate * fps, hz, hz);
                }
                pulses = voice.pulses();
            });
            const double audio = static_cast<double>(samples / block * block) / d.sample_rate;
            const double cpu = t.seconds / audio;
            say("%6d %6.0fHz %13.2f%% %12.2f %12.0f\n", block, hz, cpu * 100.0,
                t.seconds / static_cast<double>(pulses) * 1e6, 0.5 / cpu);
        }
    }
}

// WORLD's own synthesis, offline and real-time (synthesisrealtime.h), with
// the analysis' own F0: CPU seconds per second of output.
void measure_world_synthesis(const w::Analysis& a, const char* name)
{
    const double length = static_cast<double>(a.frames()) * a.frame_period_ms / 1000.0;
    const auto samples = static_cast<std::size_t>(length * a.sample_rate);
    const Timed off = time_it([&] { (void)w::synthesise(a, a.f0, samples); });
    say("\n--- WORLD's own synthesis at %.0f Hz (%s): offline Synthesis() %.2f%% CPU\n", a.sample_rate, name,
        off.seconds / length * 100.0);

    const int bins = a.bins();
    std::vector<double> spd(a.envelope.begin(), a.envelope.end());
    std::vector<double> apd(a.aperiodicity.begin(), a.aperiodicity.end());
    std::vector<double*> sp_rows(a.frames()), ap_rows(a.frames());
    for (std::size_t f = 0; f < a.frames(); ++f) {
        sp_rows[f] = spd.data() + f * static_cast<std::size_t>(bins);
        ap_rows[f] = apd.data() + f * static_cast<std::size_t>(bins);
    }
    std::vector<double> f0 = a.f0;
    for (const int buffer : {64, 256, 512}) {
        std::size_t made = 0;
        const Timed t = time_it([&] {
            WorldSynthesizer synth{};
            InitializeSynthesizer(static_cast<int>(a.sample_rate), a.frame_period_ms, a.fft_size, buffer, 100, &synth);
            made = 0;
            for (std::size_t i = 0; i < a.frames();) {
                if (AddParameters(&f0[i], 1, &sp_rows[i], &ap_rows[i], &synth) == 1) {
                    ++i;
                }
                while (Synthesis2(&synth) != 0) {
                    made += static_cast<std::size_t>(buffer);
                }
                if (IsLocked(&synth) == 1) {
                    break;
                }
            }
            DestroySynthesizer(&synth);
        });
        say("    real-time WorldSynthesizer, buffer %3d: %.2f%% CPU (%zu of %zu samples made; allocates per pulse)\n",
            buffer, t.seconds / (static_cast<double>(std::max<std::size_t>(made, 1)) / a.sample_rate) * 100.0, made,
            samples);
    }
}

// Many voices at once, as the engine would run them: every voice holding a
// syllable's vowel (moving slowly through it) on its own key, the keys spread
// over two octaves (notes 52-83, as the benchmark's speech rows), rendered in
// blocks of 128 frames at 48 kHz (59 frames at the speech's 22.05 kHz; the
// engine's resampler to 48 kHz not counted). Per block, the time for all of
// them; over 9 runs, each block's fastest (a stall of the machine lands at
// random, the voices' own bursts in every run), then the mean and the worst
// block, against the benchmark's gate of 50% of 2.67 ms.
void measure_polyphony(const w::VoiceData& d, const SpeechAudio& sp)
{
    const SpeechSyllable& y = sp.syllables()[8];
    const double fps = 1000.0 / d.frame_period_ms;
    const double r = d.sample_rate;
    const double from = static_cast<double>(y.vowel_start) / sp.sample().sample_rate() * fps;
    const double to = static_cast<double>(y.vowel_end) / sp.sample().sample_rate() * fps;
    const int block = static_cast<int>(std::lround(128.0 * r / out_rate));
    constexpr int blocks = 750; // 2 s
    const double budget = 128.0 / out_rate;
    say("\n--- Voices at once (%.0f Hz, FFT %d, blocks of %d = 128 at 48 kHz, 2 s; the gate: worst under 50%% of %.2f ms)\n",
        r, d.fft_size, block, budget * 1000.0);
    say("%7s %10s %10s %10s\n", "voices", "mean %", "worst %", "pulses/blk");
    for (const int count : {8, 16, 32, 48, 64}) {
        std::vector<std::unique_ptr<w::Voice>> voices;
        for (int v = 0; v < count; ++v) {
            voices.push_back(std::make_unique<w::Voice>(d.fft_size));
        }
        std::vector<double> best(blocks, 1e300);
        std::vector<float> out(static_cast<std::size_t>(block));
        std::uint64_t pulses = 0;
        for (int run = 0; run < 9; ++run) {
            for (int v = 0; v < count; ++v) {
                voices[static_cast<std::size_t>(v)]->start(&d, static_cast<std::uint64_t>(v));
            }
            pulses = 0;
            for (int b = 0; b < blocks; ++b) {
                const auto t0 = Clock::now();
                for (int v = 0; v < count; ++v) {
                    const double hz = osc_frequency(52 + (v * 31) / std::max(1, count - 1));
                    // Each voice through the vowel and back every 2 s, offset.
                    const double u0 = std::fmod(static_cast<double>(b) / blocks + v * 0.137, 1.0);
                    const double u1 = std::fmod(static_cast<double>(b + 1) / blocks + v * 0.137, 1.0);
                    const auto at = [&](double u) { return from + (to - from) * (u < 0.5 ? 2 * u : 2 - 2 * u); };
                    voices[static_cast<std::size_t>(v)]->render(out.data(), block, at(u0), at(u1), hz, hz);
                }
                best[static_cast<std::size_t>(b)] = std::min(best[static_cast<std::size_t>(b)], seconds_since(t0));
            }
            for (const auto& v : voices) {
                pulses += v->pulses();
            }
        }
        double sum = 0.0;
        double worst = 0.0;
        for (const double t : best) {
            sum += t;
            worst = std::max(worst, t);
        }
        say("%7d %9.1f%% %9.1f%% %10.1f\n", count, sum / blocks / budget * 100.0, worst / budget * 100.0,
            static_cast<double>(pulses) / blocks);
    }
}

// The voice against WORLD's own synthesis, same F0: level of
// the voiced part (after the voice's `lead`).
void compare_with_world(const w::Analysis& a, const w::VoiceData& d)
{
    const double length = static_cast<double>(a.frames()) * a.frame_period_ms / 1000.0;
    const auto samples = static_cast<std::size_t>(length * a.sample_rate);
    std::vector<double> f0 = a.f0;
    for (double& f : f0) {
        f = f > 0.0 ? 200.0 : 0.0;
    }
    const Audio ref = w::synthesise(a, f0, samples);
    Audio v(samples + w::Voice::lead, 0.0f);
    w::Voice voice(d.fft_size);
    voice.start(&d, 9);
    const double fps = 1000.0 / d.frame_period_ms;
    for (std::size_t at = 0; at + 64 <= v.size(); at += 64) {
        const double p0 = static_cast<double>(at) / d.sample_rate * fps;
        voice.render(v.data() + at, 64, p0, p0 + 64 / d.sample_rate * fps, 200.0, 200.0);
    }
    double rr = 0, vv = 0;
    for (std::size_t i = 0; i < samples; ++i) {
        const auto f = static_cast<std::size_t>(static_cast<double>(i) / a.sample_rate * fps);
        if (f >= f0.size() || f0[f] <= 0.0) {
            continue;
        }
        const double x = ref[i];
        const double y = v[i + w::Voice::lead];
        rr += x * x;
        vv += y * y;
    }
    say("voice vs WORLD's Synthesis() at 200 Hz, voiced part: level %+.2f dB (the pulses fall elsewhere: WORLD interpolates F0 into its unvoiced frames)\n",
        10.0 * std::log10(vv / rr));
}

// ---------------------------------------------------------------- the sets (as sing-lab)

struct ExportSinkBuffer final : ExportSink {
    Audio mono;
    bool write(const ExportBlock& block) override
    {
        for (std::uint32_t f = 0; f < block.frames; ++f) {
            mono.push_back(0.5f * (block.master.left[f] + block.master.right[f]));
        }
        return true;
    }
};

SetState make_set(const std::string& voice, int transpose)
{
    SetState s;
    s.transport.tempo_bpm = bpm;
    s.tracks.resize(1);
    SpeechSettings sp;
    sp.on = true;
    sp.voice = voice;
    sp.language = "en-us";
    sp.text = lyric;
    s.tracks[0].a.speech = sp;
    ClipContents c;
    c.beats = 16;
    for (const Note& n : melody) {
        ClipNote cn;
        cn.pitch = static_cast<std::uint8_t>(n.key + transpose);
        cn.start = static_cast<ClipTick>(std::lround(n.beat * 960));
        cn.length = static_cast<ClipTick>(std::lround(n.beats * 960));
        cn.velocity = 127;
        c.notes.push_back(cn);
    }
    s.clips.push_back({1, c, false});
    SceneContents scene;
    scene.slots = {1};
    scene.beats = 16;
    s.scenes.push_back({1, scene});
    clamp_set_state(s);
    return s;
}

double voiced_share(const Audio& x, double from, double to, double sr)
{
    int n = 0, v = 0;
    for (double t = from; t < to; t += 0.005) {
        ++n;
        v += yin(x, t, sr) > 0.0 ? 1 : 0;
    }
    return n > 0 ? static_cast<double>(v) / n : 0.0;
}

double rms(const Audio& a)
{
    double s = 0.0;
    for (const float f : a) {
        s += static_cast<double>(f) * f;
    }
    return std::sqrt(s / static_cast<double>(std::max<std::size_t>(1, a.size())));
}

// ---------------------------------------------------------------- Japanese NEURAL (issues #432, #433)

// One per syllable: how alike one period is to the next at the note's pitch
// (the most alike of five places in the note's middle), as the Signal
// Cathedral experiment measured it: under 0.8 the note is whispered or gone.
double likeness(const Audio& x, std::size_t a, std::size_t b, int key)
{
    const auto nccf = [&](std::size_t centre, int lag, int half) {
        double xy = 0, xx = 1e-9, yy = 1e-9;
        for (int i = -half; i < half; ++i) {
            const long long p = static_cast<long long>(centre) + i - lag / 2;
            const long long q = p + lag;
            if (p < 0 || q >= static_cast<long long>(x.size())) {
                continue;
            }
            const double u = x[static_cast<std::size_t>(p)];
            const double v = x[static_cast<std::size_t>(q)];
            xy += u * v;
            xx += u * u;
            yy += v * v;
        }
        return xy / std::sqrt(xx * yy);
    };
    const double period = out_rate / osc_frequency(key);
    const int per = std::max(1, static_cast<int>(900.0 / period));
    const int half = static_cast<int>(5 * period);
    double top = -1.0;
    for (const double at : {0.45, 0.55, 0.65, 0.75, 0.85}) {
        const std::size_t c = a + static_cast<std::size_t>(at * static_cast<double>(b - a));
        for (int lag = static_cast<int>(per * period * 0.955); lag <= static_cast<int>(per * period * 1.045) + 1; ++lag) {
            top = std::max(top, nccf(c, lag, half));
        }
    }
    return top;
}

// A long note's level swing: the 95th less the 5th percentile of its level
// (two periods every 5 ms) over 35-90 % of it.
double swing(const Audio& x, std::size_t a, std::size_t b, int key)
{
    const double period = out_rate / osc_frequency(key);
    const auto h = static_cast<std::size_t>(2 * period);
    std::vector<double> lev;
    for (std::size_t c = a + (b - a) * 35 / 100; c < a + (b - a) * 90 / 100; c += static_cast<std::size_t>(0.005 * out_rate)) {
        double g = 0;
        for (std::size_t i = c; i < std::min(x.size(), c + h); ++i) {
            g += static_cast<double>(x[i]) * x[i];
        }
        lev.push_back(10 * std::log10(std::max(1e-12, g / static_cast<double>(h))));
    }
    std::ranges::sort(lev);
    return lev.empty() ? 0.0 : lev[lev.size() * 95 / 100] - lev[lev.size() * 5 / 100];
}

// The render of `request`, kept in `cache` so that every run sings the same
// one (a NEURAL voice's renders differ every time).
std::shared_ptr<const SpeechAudio> cached_render(const SpeechRequest& request, const fs::path& cache)
{
    if (std::ifstream in(cache, std::ios::binary); in) {
        double rate = 0;
        std::uint64_t frames = 0;
        std::uint64_t count = 0;
        in.read(reinterpret_cast<char*>(&rate), sizeof rate);
        in.read(reinterpret_cast<char*>(&frames), sizeof frames);
        Audio audio(frames);
        in.read(reinterpret_cast<char*>(audio.data()), static_cast<std::streamsize>(frames * sizeof(float)));
        in.read(reinterpret_cast<char*>(&count), sizeof count);
        std::vector<SpeechSyllable> marks(count);
        for (SpeechSyllable& m : marks) {
            std::int64_t v[4];
            in.read(reinterpret_cast<char*>(v), sizeof v);
            m.start = v[0];
            m.end = v[1];
            m.vowel_start = v[2];
            m.vowel_end = v[3];
        }
        if (in) {
            return SpeechAudio::make(Sample::make_mono(rate, audio), std::move(marks));
        }
    }
    const pun::speech::Rendered r = pun::speech::render(request);
    if (!r.ok()) {
        say("render failed: %s\n", r.error.c_str());
        return nullptr;
    }
    std::ofstream o(cache, std::ios::binary);
    const double rate = r.speech->sample().sample_rate();
    const auto frames = static_cast<std::uint64_t>(r.speech->sample().frames());
    o.write(reinterpret_cast<const char*>(&rate), sizeof rate);
    o.write(reinterpret_cast<const char*>(&frames), sizeof frames);
    o.write(reinterpret_cast<const char*>(r.speech->sample().channel(0)), static_cast<std::streamsize>(frames * sizeof(float)));
    const std::uint64_t count = r.speech->syllables().size();
    o.write(reinterpret_cast<const char*>(&count), sizeof count);
    for (const SpeechSyllable& m : r.speech->syllables()) {
        const std::int64_t v[4] = {m.start, m.end, m.vowel_start, m.vowel_end};
        o.write(reinterpret_cast<const char*>(v), sizeof v);
    }
    return r.speech;
}

// world_eval <out dir> <voices folder> <onnxruntime> japanese: Japanese
// phrases sung by Hi Fi Captain (female) and Tsukuyomi-chan, a note per
// syllable (0.3, 0.3, 0.6 and 1.2 s in turn), in TUNE and WORLD at the NEURAL
// kind's defaults: the weak notes (likeness under 0.8) and the long notes'
// level swing. The renders are kept in <out dir>/cache, so a later run (a
// changed build) sings the same ones.
int japanese(const fs::path& out, const fs::path& folder)
{
    pun::speech::set_neural_voice_folder(folder.string());
    pun::speech::set_japanese_dictionary((folder / pun::speech::japanese_dictionary_folder_name).string());
    fs::create_directories(out / "cache");
    report = std::fopen((out / "report.txt").string().c_str(), "w");
    const std::vector<std::string> phrases = {
        "かみの つきの したで めざめた", "すなに かかれた ばんごー", "ひかりだけで かおが ない",
        "ちって ゆくのわ やくそく",     "わすれて しまうのならば", "きみの なまえを よぶよ",
        "ふたりとも かてない",          "つめたい てを にぎって",
    };
    constexpr double jbpm = 100.0;
    constexpr double beats[] = {0.5, 0.5, 1.0, 2.0};
    constexpr int keys[] = {67, 69, 71, 72, 74, 72, 71, 69};
    std::vector<std::pair<std::string, std::string>> voices; // id, tag
    for (const auto& nv : pun::speech::neural_voices()) {
        if (nv.id.find("hi_fi_captain") != std::string::npos && nv.id.find("female") != std::string::npos) {
            voices.emplace_back(nv.id, "hifi-female");
        } else if (nv.id.find("tsukuyomi") != std::string::npos) {
            voices.emplace_back(nv.id, "tsukuyomi");
        }
    }
    for (const auto& [id, tag] : voices) {
        for (const SpeechMode mode : {SpeechMode::tune, SpeechMode::world}) {
            const char* mode_name = mode == SpeechMode::world ? "WORLD" : "TUNE";
            Audio all;
            int notes = 0;
            int weak = 0;
            std::vector<double> swings;
            std::string weak_list;
            std::string long_list;
            for (std::size_t p = 0; p < phrases.size(); ++p) {
                SetState s;
                s.transport.tempo_bpm = jbpm;
                s.tracks.resize(1);
                SpeechSettings sp;
                sp.on = true;
                sp.voice = id;
                sp.language = "ja";
                sp.text = phrases[p];
                sp.mode = mode;
                s.tracks[0].a.speech = sp;
                s.tracks[0].a.speech_controls = pun::ui::speech_kind_controls(pun::ui::speech_voice_kind(id));
                for (const SpeechRequest& rq : missing_speech(s)) {
                    const auto speech = cached_render(rq, out / "cache" / (tag + "-" + std::to_string(p) + ".bin"));
                    if (speech) {
                        (void)add_speech(s, rq, speech);
                    }
                }
                const auto& renders = s.tracks[0].a.speech_renders;
                if (renders.empty() || !renders[0].speech) {
                    continue;
                }
                const std::size_t count = renders[0].speech->syllables().size();
                ClipContents c;
                double at = 1.0;
                std::vector<std::pair<double, double>> spans;
                for (std::size_t i = 0; i < count; ++i) {
                    ClipNote cn;
                    cn.pitch = static_cast<std::uint8_t>(keys[i % 8]);
                    cn.start = static_cast<ClipTick>(std::lround(at * 960));
                    cn.length = static_cast<ClipTick>(std::lround(beats[i % 4] * 960));
                    cn.velocity = 127;
                    c.notes.push_back(cn);
                    spans.emplace_back(at, beats[i % 4]);
                    at += beats[i % 4];
                }
                c.beats = static_cast<std::uint32_t>(std::ceil((at + 1.0) / 4.0) * 4.0);
                s.clips.push_back({1, c, false});
                SceneContents scene;
                scene.slots = {1};
                scene.beats = c.beats;
                s.scenes.push_back({1, scene});
                clamp_set_state(s);
                ExportSettings es;
                es.range = ExportRange::scene_bars(1);
                ExportSinkBuffer sink;
                ExportRender ex(s, es);
                if (ex.run(sink).status != ExportStatus::done) {
                    say("export failed\n");
                    continue;
                }
                const Audio& x = sink.mono;
                for (std::size_t i = 0; i < count; ++i) {
                    const double jbeat = 60.0 / jbpm;
                    const auto a = static_cast<std::size_t>(spans[i].first * jbeat * out_rate);
                    const auto b = std::min(x.size(), static_cast<std::size_t>((spans[i].first + spans[i].second) * jbeat * out_rate));
                    if (b <= a) {
                        continue;
                    }
                    ++notes;
                    const int key = keys[i % 8];
                    const double like = likeness(x, a, b, key);
                    if (like < 0.8) {
                        ++weak;
                        char line[96];
                        std::snprintf(line, sizeof line, " %zu.%zu(%.2f)", p + 1, i + 1, like);
                        weak_list += line;
                    }
                    if (static_cast<double>(b - a) > 0.4 * out_rate) {
                        swings.push_back(swing(x, a, b, key));
                        if (spans[i].second >= 2.0) {
                            char line[64];
                            std::snprintf(line, sizeof line, " %.1f", swings.back());
                            long_list += line;
                        }
                    }
                }
                all.insert(all.end(), x.begin(), x.end());
                all.insert(all.end(), static_cast<std::size_t>(0.3 * out_rate), 0.0f);
            }
            std::ranges::sort(swings);
            say("%-12s %-5s notes %3d, weak %2d (%4.1f %%)%s\n", tag.c_str(), mode_name, notes, weak,
                notes > 0 ? 100.0 * weak / notes : 0.0, weak_list.c_str());
            if (!swings.empty()) {
                say("%-12s %-5s long notes %zu: swing %.1f dB in the middle, %.1f at most; 1.2 s notes:%s\n", tag.c_str(),
                    mode_name, swings.size(), swings[swings.size() / 2], swings.back(), long_list.c_str());
            }
            // At the export's own level (before and after compare).
            write_wav(out / (std::string(mode == SpeechMode::world ? "world-" : "tune-") + tag + ".wav"), all, 1.0);
        }
    }
    std::fclose(report);
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc >= 5 && std::string(argv[4]) == "japanese") {
        std::string error;
        if (!pun::speech::load_neural_runtime(argv[3], &error)) {
            std::printf("runtime: %s\n", error.c_str());
        }
        return japanese(argv[1], argv[2]);
    }
    if (argc < 4) {
        std::fprintf(stderr, "world_eval <out dir> <voices pack> <onnxruntime> [classic|neural]\n");
        return 2;
    }
    const fs::path out = argv[1];
    fs::create_directories(out);
    const fs::path voices = out / "scratch-voices";
    fs::create_directories(voices);
    if (pun::platform::installed_voice_packs(voices).empty()) {
        const auto r = pun::platform::install_voice_pack(argv[2], voices);
        std::printf("install: %s %s %s\n", r.ok ? "ok" : "FAILED", r.reason.c_str(), r.detail.c_str());
    }
    pun::speech::set_neural_voice_folder(voices.string());
    std::string error;
    if (!pun::speech::load_neural_runtime(argv[3], &error)) {
        std::printf("runtime: %s\n", error.c_str());
    }
    std::string neural_id;
    for (const auto& nv : pun::speech::neural_voices()) {
        if (nv.id.find("ljspeech") != std::string::npos) {
            neural_id = nv.id;
        }
    }
    const std::string only = argc > 4 && std::string(argv[4]) != "all" ? argv[4] : "";
    const bool mode_only = argc > 5 && std::string(argv[5]) == "mode"; // issue #420: MODE WORLD in the engine
    const bool quality_only = mode_only || (argc > 5 && std::string(argv[5]) == "quality");
    report = std::fopen((out / "report.txt").string().c_str(), "w");

    struct Want {
        std::string id, tag;
        int transpose;
    };
    for (const Want& want : {Want{SpeechSettings::default_voice, "classic", -3}, Want{neural_id, "neural", 0}}) {
        if ((!only.empty() && only != want.tag) || want.id.empty()) {
            continue;
        }
        // The render: CLASSIC is the same every time; NEURAL, the best of 5
        // takes by how voiced "home" and "light" are (as sing-lab).
        SetState set;
        std::shared_ptr<const SpeechAudio> speech;
        double best = -1.0;
        for (int take = 0; take < (want.tag == "neural" ? 5 : 1); ++take) {
            SetState s = make_set(want.id, want.transpose);
            if (const auto failed = pun::speech::render_missing(s); !failed.empty()) {
                say("render failed: %s\n", failed[0].error.c_str());
                break;
            }
            const auto sp = s.tracks[0].a.speech_renders[0].speech;
            if (sp->syllables().size() != melody.size()) {
                continue;
            }
            const double r = sp->sample().sample_rate();
            const Audio whole(sp->sample().channel(0), sp->sample().channel(0) + sp->sample().frames());
            double score = 1.0;
            for (const std::size_t i : {std::size_t{3}, std::size_t{8}}) {
                const auto& y = sp->syllables()[i];
                score = std::min(score, voiced_share(whole, static_cast<double>(y.vowel_start) / r,
                                                     static_cast<double>(y.vowel_end) / r, r));
            }
            if (score > best) {
                best = score;
                set = s;
                speech = sp;
            }
        }
        if (!speech) {
            continue;
        }
        const double r = speech->sample().sample_rate();
        const Audio whole(speech->sample().channel(0), speech->sample().channel(0) + speech->sample().frames());
        say("\n===== %s (%s), transpose %+d, %.2f s at %.0f Hz\n", want.tag.c_str(), want.id.c_str(), want.transpose,
            static_cast<double>(whole.size()) / r, r);

        // --- Costs (left out with a 5th argument "quality").
        if (!quality_only) {
            measure_analysis(whole, r, "the render");
            const Audio whole48 = resample(whole, r, out_rate);
            {
                say("\n--- Analysis at 48 kHz (the render resampled), DIO+StoneMask, 5 ms:\n");
                w::Analysis a48;
                const double secs = static_cast<double>(whole48.size()) / out_rate;
                const Timed t = time_it([&] { a48 = w::analyse(whole48.data(), whole48.size(), out_rate, {}); }, 1.0);
                const auto d48 = w::prepare(a48);
                say("    analyse %.1f ms/s, FFT %d, kept %.0f KB/s, voice data %.0f KB/s\n", t.seconds / secs * 1000.0,
                    a48.fft_size, static_cast<double>(a48.bytes()) / secs / 1024.0,
                    static_cast<double>(d48->bytes()) / secs / 1024.0);
                measure_voice(*d48, "48 kHz analysis");
                measure_world_synthesis(a48, "48 kHz");
            }
            const w::Analysis a5 = w::analyse(whole.data(), whole.size(), r, {});
            const auto d5 = w::prepare(a5);
            measure_voice(*d5, "22.05 kHz analysis (the render's own rate), 5 ms");
            measure_world_synthesis(a5, "22.05 kHz");
            compare_with_world(a5, *d5);
            measure_polyphony(*d5, *speech);
            measure_polyphony(*w::prepare(w::analyse(whole48.data(), whole48.size(), out_rate, {})), *speech);
        }

        // --- The line.
        std::vector<std::pair<std::string, Sung>> renders;
        // The engine's export of the set, in `mode`; `kind`: with the voice
        // kind's movement defaults (ADR 0447), else the set's (TUNE's own).
        const auto exported = [&](SpeechMode mode, bool kind) {
            SetState s = set;
            s.tracks[0].a.speech.mode = mode;
            if (kind) {
                s.tracks[0].a.speech_controls = pun::ui::speech_kind_controls(pun::ui::speech_voice_kind(want.id));
            }
            ExportSettings es;
            es.range = ExportRange::scene_bars(1);
            ExportSinkBuffer sink;
            ExportRender ex(s, es);
            if (ex.run(sink).status != ExportStatus::done) {
                say("export failed\n");
            }
            Sung a;
            a.audio.assign(static_cast<std::size_t>(total_s * out_rate), 0.0f);
            const auto lead = static_cast<std::size_t>(lead_s * out_rate);
            for (std::size_t f = 0; f < sink.mono.size() && lead + f < a.audio.size(); ++f) {
                a.audio[lead + f] = sink.mono[f];
            }
            for (std::size_t i = 0; i < melody.size(); ++i) {
                const auto& y = speech->syllables()[i];
                const double onset = static_cast<double>(y.vowel_start - y.start) / r;
                a.spans.push_back({note_t(i), note_t(i) + onset, note_t(i) + note_len(i), note_t(i) + note_len(i)});
            }
            return a;
        };
        if (mode_only) {
            // Issue #420: MODE WORLD as the app plays it, beside TUNE, both
            // with the kind's defaults; and WORLD with the movement off.
            renders.emplace_back("tune-" + want.tag, exported(SpeechMode::tune, true));
            renders.emplace_back("world-mode-" + want.tag, exported(SpeechMode::world, true));
            renders.emplace_back("world-mode-" + want.tag + "-still", exported(SpeechMode::world, false));
        } else {
            renders.emplace_back("tune-" + want.tag + "-A", exported(SpeechMode::tune, false));
        }
        if (!mode_only) {
            // The vowels sung voiced (the F0 filled in where the tracker found none).
            std::vector<std::pair<std::size_t, std::size_t>> vowels;
            for (const auto& y : speech->syllables()) {
                vowels.emplace_back(static_cast<std::size_t>(y.vowel_start), static_cast<std::size_t>(y.vowel_end));
            }
            const auto data = [&](w::PitchMethod method, double period, bool fill) {
                w::AnalysisOptions o;
                o.pitch = method;
                o.frame_period_ms = period;
                if (fill) {
                    o.voiced_spans = vowels;
                }
                return w::prepare(w::analyse(whole.data(), whole.size(), r, o));
            };
            const auto dh = data(w::PitchMethod::harvest, 5.0, true);
            renders.emplace_back("world-" + want.tag, sing_world(*speech, *dh, want.transpose, false));
            renders.emplace_back("world-" + want.tag + "-moving", sing_world(*speech, *dh, want.transpose, true));
            renders.emplace_back("world-" + want.tag + "-dio",
                                 sing_world(*speech, *data(w::PitchMethod::dio, 5.0, true), want.transpose, false));
            renders.emplace_back("world-" + want.tag + "-10ms",
                                 sing_world(*speech, *data(w::PitchMethod::harvest, 10.0, true), want.transpose, false));
            renders.emplace_back("world-" + want.tag + "-unfilled",
                                 sing_world(*speech, *data(w::PitchMethod::harvest, 5.0, false), want.transpose, false));
        }

        // One level for the voice: WORLD's renders matched to TUNE's loudness,
        // then the loudest file at -1 dBFS.
        const double tune_rms = rms(renders[0].second.audio);
        for (std::size_t k = 1; k < renders.size(); ++k) {
            const double g = tune_rms / std::max(1e-9, rms(renders[k].second.audio));
            for (float& f : renders[k].second.audio) {
                f = static_cast<float>(f * g);
            }
        }
        float peak = 0.0f;
        for (const auto& [name, s] : renders) {
            for (const float f : s.audio) {
                peak = std::max(peak, std::abs(f));
            }
        }
        const double gain = std::pow(10.0, -1.0 / 20.0) / peak;
        for (const auto& [name, s] : renders) {
            write_wav(out / (name + ".wav"), s.audio, gain);
        }

        say("\nF0 of the notes, cents off the note (steady part: vowel +80 ms to its end -50 ms; YIN every 5 ms)\n");
        say("%-24s %-8s %6s %8s %7s %7s %8s %7s\n", "render", "note", "vowel", "mean", "sd", "jump", "attack",
            "voiced");
        for (const auto& [name, s] : renders) {
            for (std::size_t i = 0; i < melody.size(); ++i) {
                if (note_len(i) < 0.6) {
                    continue;
                }
                const Span& p = s.spans[i];
                const NoteStats st = analyse_note(s.audio, p.vowel_on, p.vowel_off, melody[i].key + want.transpose);
                say("%-24s %-8s %5.2fs %+8.1f %7.1f %7.1f %+8.1f %6.0f%%\n", name.c_str(),
                    speech->syllables()[i].text.c_str(), p.vowel_off - p.vowel_on, st.mean, st.sd, st.jump, st.attack,
                    st.voiced * 100);
            }
        }
        say("\nF0 traces of the long notes, cents off the note every 40 ms from the vowel on (. = unvoiced)\n");
        for (const std::size_t i : {std::size_t{3}, std::size_t{8}}) {
            for (const auto& [name, s] : renders) {
                const double hz = osc_frequency(melody[i].key + want.transpose);
                say("%-6s %-24s", speech->syllables()[i].text.c_str(), name.c_str());
                for (double t = s.spans[i].vowel_on; t < s.spans[i].vowel_off; t += 0.04) {
                    const double f = yin(s.audio, t);
                    if (f > 0.0) {
                        say(" %+4.0f", 1200.0 * std::log2(f / hz));
                    } else {
                        say("    .");
                    }
                }
                say("\n");
            }
        }
    }
    std::fclose(report);
    return 0;
}
