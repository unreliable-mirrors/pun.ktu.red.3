// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The factory sounds by rendering (issue #182, ADR 0208): nobody listens to
// them while they are made, so each is checked offline. Every sound plays a
// C3 (note 60, 0021) at full velocity for a while and is released (the
// basses and leads also a short legato phrase), into a buffer, the master
// LIMIT off, and the render is analysed:
// - its level: the loudest 300 ms window's RMS, about -18..-8 dBFS, and
//   within 6 dB of every other sound of its family;
// - no clipping: the peak below 0 dBFS (no limiter to hide it);
// - the envelopes as meant: pads swell in slowly and ring on after the
//   note off, bells and keys strike at once and die away, basses and leads
//   speak at once;
// - the spectra: the basses' energy mostly below 200 Hz, the bells' partials
//   off the harmonic series (FM), the leads' slide (GLIDE: one voice, the
//   new note after the slide);
// - issue #246, INSTRUMENTS: the organs speak at once, hold and stop with
//   the key; the choir swells in, holds and rings on, and peaks at its
//   vowel's formants (the levels within 6 dB per row, 8 across the family).
// The levels are printed (INFO, and on stdout with -s). With
// PUN_SOUNDS_WAV_DIR set, each render is written there as a WAV to listen
// to; with PUN_FACTORY_SOUNDS_FILE set, that library file is rendered
// instead of the built-in one (for tuning the JSON without a rebuild).

#include "FactorySounds.h"

#include "support/audio_buffer.hpp"
#include "support/offline_render.hpp"
#include "support/signal_analysis.hpp"
#include "support/wav_file.hpp"

#include <pun/engine/effect.hpp>
#include <pun/engine/engine.hpp>
#include <pun/ui/factory_sounds.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <numbers>
#include <sstream>
#include <string>
#include <vector>

namespace u = pun::ui;
namespace e = pun::engine;
using pun::test::AudioBuffer;

namespace {

constexpr double rate = 48000.0;
constexpr double c3_hz = 261.6255653005986; // note 60

// An environment variable's value (empty: unset).
std::string env(const char* name)
{
#ifdef _MSC_VER
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, name) != 0 || value == nullptr) {
        return {};
    }
    std::string out(value);
    std::free(value);
    return out;
#else
    const char* value = std::getenv(name);
    return value != nullptr ? std::string(value) : std::string();
#endif
}

const std::vector<u::FactorySound>& library()
{
    static const std::vector<u::FactorySound> lib = [] {
        if (const auto file = env("PUN_FACTORY_SOUNDS_FILE"); !file.empty()) {
            std::ifstream in(file, std::ios::binary);
            std::stringstream s;
            s << in.rdbuf();
            return pun::app::read_factory_sounds(s.str());
        }
        return pun::app::factory_sounds();
    }();
    return lib;
}

std::unique_ptr<e::Engine> engine_with(const u::FactorySound& sound)
{
    auto engine = std::make_unique<e::Engine>();
    engine->set_master_limit_on(false); // a clip must show
    engine->prepare(rate, 512);
    u::TrackSound base;
    base.track = engine->capture_track(0);
    base.channel = engine->capture_channel(0);
    base.modulators = engine->capture_modulators();
    const auto plan = u::plan_factory_sound(sound, 0, base);
    REQUIRE(plan.dropped == 0);
    REQUIRE(engine->restore_track(0, plan.sound.track));
    REQUIRE(engine->restore_track_channel(0, plan.sound.channel));
    REQUIRE(engine->restore_modulator_bank(plan.sound.modulators));
    return engine;
}

std::int64_t frames_of(double seconds)
{
    return std::llround(seconds * rate);
}

// The note starts here: the sound is in place by then.
constexpr double onset = 0.05;

struct Note {
    int pitch = 60;
    double on = onset;
    double off = 1.0;
};

AudioBuffer render(const u::FactorySound& sound, const std::vector<Note>& notes, double seconds)
{
    auto engine = engine_with(sound);
    pun::test::OfflineRenderOptions o;
    o.blocks = pun::test::BlockSizes::fixed(256);
    for (const auto& n : notes) {
        o.script.push_back({frames_of(n.on), e::Command::make_note_on(static_cast<std::uint8_t>(n.pitch), 1.0f, 0, 0)});
        o.script.push_back({frames_of(n.off), e::Command::make_note_off(static_cast<std::uint8_t>(n.pitch), 0, 0)});
    }
    return pun::test::render_offline(*engine, frames_of(seconds), o);
}

// The mean power of both channels over [from, to) seconds.
double power(const AudioBuffer& b, double from, double to)
{
    const auto a = static_cast<std::size_t>(std::clamp<std::int64_t>(frames_of(from), 0, static_cast<std::int64_t>(b.frames())));
    const auto z = static_cast<std::size_t>(std::clamp<std::int64_t>(frames_of(to), 0, static_cast<std::int64_t>(b.frames())));
    if (z <= a) {
        return 0.0;
    }
    double sum = 0.0;
    for (const auto& c : b.channels) {
        for (std::size_t i = a; i < z; ++i) {
            sum += static_cast<double>(c[i]) * static_cast<double>(c[i]);
        }
    }
    return sum / static_cast<double>((z - a) * b.channels.size());
}

double db(double p)
{
    return p > 0.0 ? 10.0 * std::log10(p) : -300.0;
}

// The loudest 300 ms window's RMS (dBFS) between `from` and `to`.
double level_db(const AudioBuffer& b, double from, double to)
{
    double best = 0.0;
    for (double t = from; t + 0.3 <= to + 1e-9; t += 0.05) {
        best = std::max(best, power(b, t, t + 0.3));
    }
    return db(best);
}

double peak_of(const AudioBuffer& b)
{
    double p = 0.0;
    for (const auto& c : b.channels) {
        p = std::max(p, pun::test::peak(c));
    }
    return p;
}

// Both channels summed, `n` frames from `from` seconds.
std::vector<float> mono(const AudioBuffer& b, double from, std::size_t n)
{
    std::vector<float> out(n, 0.0f);
    const auto a = static_cast<std::size_t>(frames_of(from));
    for (std::size_t i = 0; i < n && a + i < b.frames(); ++i) {
        out[i] = 0.5f * (b.channels[0][a + i] + b.channels[1][a + i]);
    }
    return out;
}

// The power spectrum of `x` (a power of two long), Hann-windowed: bin k is
// k x rate / n Hz.
std::vector<double> spectrum(const std::vector<float>& x)
{
    const std::size_t n = x.size();
    std::vector<std::complex<double>> a(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(n));
        a[i] = static_cast<double>(x[i]) * w;
    }
    for (std::size_t i = 1, j = 0; i < n; ++i) { // bit reversal
        std::size_t bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            std::swap(a[i], a[j]);
        }
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const std::complex<double> w = std::polar(1.0, -2.0 * std::numbers::pi / static_cast<double>(len));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<double> wk(1.0, 0.0);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const auto u1 = a[i + k];
                const auto v = a[i + k + len / 2] * wk;
                a[i + k] = u1 + v;
                a[i + k + len / 2] = u1 - v;
                wk *= w;
            }
        }
    }
    std::vector<double> p(n / 2);
    for (std::size_t k = 0; k < n / 2; ++k) {
        p[k] = std::norm(a[k]);
    }
    return p;
}

constexpr std::size_t fft_n = 16384;

// The share of the spectrum's power below `hz` (DC left out).
double share_below(const std::vector<double>& p, double hz)
{
    const double bin_hz = rate / static_cast<double>(fft_n);
    double low = 0.0;
    double all = 0.0;
    for (std::size_t k = 1; k < p.size(); ++k) {
        all += p[k];
        if (static_cast<double>(k) * bin_hz < hz) {
            low += p[k];
        }
    }
    return all > 0.0 ? low / all : 0.0;
}

// The strongest partial (within 30 dB of the loudest) that is off the
// harmonic series of `f0` by the most, as a share of f0 (0: on it).
double most_inharmonic(const std::vector<double>& p, double f0)
{
    const double bin_hz = rate / static_cast<double>(fft_n);
    const double top = *std::max_element(p.begin() + 1, p.end());
    double worst = 0.0;
    for (std::size_t k = 2; k + 2 < p.size(); ++k) {
        if (p[k] < top * 1e-3 || p[k] < p[k - 1] || p[k] < p[k + 1] || p[k] < p[k - 2] || p[k] < p[k + 2]) {
            continue; // not a peak, or more than 30 dB down
        }
        const double f = static_cast<double>(k) * bin_hz;
        const double n = std::max(1.0, std::round(f / f0));
        worst = std::max(worst, std::abs(f - n * f0) / f0);
    }
    return worst;
}

double fundamental(const u::FactorySound& s, int pitch = 60)
{
    const auto& osc = s.track.a.osc;
    return c3_hz * std::exp2(static_cast<double>(osc.oct) + osc.cents / 1200.0 + (pitch - 60) / 12.0);
}

bool has_glide(const u::FactorySound& s)
{
    return std::any_of(s.midi_fx.slots.begin(), s.midi_fx.slots.end(),
                       [](const auto& slot) { return slot.type == e::MidiFxType::glide; });
}

void write_wav(const u::FactorySound& s, const AudioBuffer& b, const char* what)
{
    const auto dir = env("PUN_SOUNDS_WAV_DIR");
    if (dir.empty()) {
        return;
    }
    std::string name = std::string(u::sound_family_key(s.family)) + "-" + s.name + what + ".wav";
    std::replace(name.begin(), name.end(), ' ', '-');
    std::filesystem::create_directories(dir);
    pun::test::write_wav(std::filesystem::path(dir) / name, b);
}

struct Timing {
    double hold = 1.5;
    double tail = 1.2;
};

Timing timing_of(u::SoundFamily f)
{
    switch (f) {
    case u::SoundFamily::pads: return {3.0, 2.5};
    case u::SoundFamily::textures: return {3.0, 2.5};
    case u::SoundFamily::bells_keys: return {2.0, 2.0};
    case u::SoundFamily::instruments: return {2.5, 2.0};
    case u::SoundFamily::basses:
    case u::SoundFamily::leads: break;
    }
    return {};
}

struct Measured {
    std::string name;
    std::string group;
    double level = 0.0;
};

// Renders and checks every sound of a family; their levels.
std::vector<Measured> check_family(u::SoundFamily family)
{
    std::vector<Measured> out;
    for (const auto& s : library()) {
        if (s.family != family) {
            continue;
        }
        const Timing t = timing_of(family);
        const double off = onset + t.hold;
        const auto b = render(s, {{60, onset, off}}, off + t.tail);
        write_wav(s, b, "");
        const double level = level_db(b, onset, off + 0.3);
        const double peak = peak_of(b);
        const double max_p = std::pow(10.0, level / 10.0);
        const double attack = power(b, onset, onset + 0.03) / max_p;      // the first 30 ms, of the loudest
        const double end = power(b, off - 0.3, off) / max_p;              // the last 300 ms held
        const double ring = power(b, off + 0.3, off + 0.6) / max_p;       // 300 ms after the note off
        const auto p = spectrum(mono(b, onset + std::min(0.4, t.hold * 0.25), fft_n));
        const double low = share_below(p, 200.0);
        const double inharmonic = most_inharmonic(p, fundamental(s));
        std::printf("%-14s %-12s level %6.1f dBFS  peak %6.1f dBFS  attack %6.1f dB  end %6.1f dB  ring %6.1f dB  "
                    "<200 Hz %3.0f%%  off-series %4.2f\n",
                    s.name.c_str(), std::string(u::sound_family_name(family)).c_str(), level, 20.0 * std::log10(peak),
                    db(attack), db(end), db(ring), 100.0 * low, inharmonic);
        INFO(s.name << ": level " << level << " dBFS, peak " << 20.0 * std::log10(peak) << " dBFS, attack " << db(attack)
                    << " dB, end " << db(end) << " dB, ring " << db(ring) << " dB, below 200 Hz " << low
                    << ", off the series " << inharmonic);
        CHECK(level >= -18.0);
        CHECK(level <= -8.0);
        CHECK(peak < 1.0); // no clipping at full velocity
        switch (family) {
        case u::SoundFamily::pads:
            CHECK(db(attack) < -10.0); // swells in
            CHECK(db(ring) > -20.0);   // rings on after the note off
            break;
        case u::SoundFamily::bells_keys:
            CHECK(db(attack) > -6.0); // strikes at once
            CHECK(db(end) < -6.0);    // dies away while held
            break;
        case u::SoundFamily::basses:
            CHECK(db(attack) > -8.0); // speaks at once
            CHECK(low > 0.5);         // most of it below 200 Hz
            break;
        case u::SoundFamily::leads:
            CHECK(db(attack) > -10.0);
            CHECK(has_glide(s)); // mono, with GLIDE
            CHECK(low < 0.5);    // above the bass
            break;
        case u::SoundFamily::textures:
            if (s.track.amp.sustain_level > 0.0f && s.track.amp.release_seconds >= 1.0) {
                CHECK(db(ring) > -30.0); // a held texture rings on (a ping dies away)
            }
            break;
        case u::SoundFamily::instruments:
            CHECK(db(end) > -3.0); // organs and choir hold at full sustain
            if (s.group == "organs") {
                CHECK(db(attack) > -6.0); // speaks at once
                CHECK(db(ring) < -30.0);  // and stops with the key
            } else if (s.group == "choir") {
                CHECK(db(attack) < -10.0); // swells in
                CHECK(db(ring) > -20.0);   // the release and the REVERB ring on
            } else {
                FAIL("an INSTRUMENTS sound without a known group: " << s.group);
            }
            break;
        }
        out.push_back({s.name, s.group, level});
    }
    return out;
}

void check_consistent(const std::vector<Measured>& levels, std::size_t at_least = 5, double span_db = 6.0)
{
    REQUIRE(levels.size() >= at_least);
    const auto [lo, hi] = std::minmax_element(levels.begin(), levels.end(),
                                              [](const Measured& a, const Measured& b) { return a.level < b.level; });
    INFO("quietest " << lo->name << " " << lo->level << " dBFS, loudest " << hi->name << " " << hi->level << " dBFS");
    CHECK(hi->level - lo->level <= span_db);
}

} // namespace

TEST_CASE("factory sounds render: PADS at a sane level, swelling in and ringing on", "[ui][sounds][render]")
{
    check_consistent(check_family(u::SoundFamily::pads));
}

TEST_CASE("factory sounds render: BELLS AND KEYS strike, die away, partials off the series", "[ui][sounds][render]")
{
    const auto levels = check_family(u::SoundFamily::bells_keys);
    check_consistent(levels);
    // The bells (FM at a ratio off the whole numbers) are inharmonic.
    for (const auto& s : library()) {
        if (s.family == u::SoundFamily::bells_keys && s.track.fm.on() &&
            std::abs(s.track.fm.ratio - std::round(s.track.fm.ratio)) > 0.05) {
            const auto b = render(s, {{60, onset, onset + 1.0}}, onset + 1.0);
            const auto p = spectrum(mono(b, onset + 0.02, fft_n));
            INFO(s.name);
            CHECK(most_inharmonic(p, fundamental(s)) > 0.1);
        }
    }
}

TEST_CASE("factory sounds render: BASSES at a sane level, mostly below 200 Hz", "[ui][sounds][render]")
{
    check_consistent(check_family(u::SoundFamily::basses));
}

TEST_CASE("factory sounds render: LEADS at a sane level, speaking at once", "[ui][sounds][render]")
{
    check_consistent(check_family(u::SoundFamily::leads));
}

TEST_CASE("factory sounds render: TEXTURES at a sane level", "[ui][sounds][render]")
{
    check_consistent(check_family(u::SoundFamily::textures));
}

TEST_CASE("factory sounds render: INSTRUMENTS at a sane level, organs at once, the choir swelling in",
          "[ui][sounds][render]")
{
    // Within each row (group) 6 dB as in the other families; across the
    // family 8 dB: the choir's formant peaks give it a crest factor of about
    // 14 dB (peaks from the saw edges ringing the EQ bells), so its RMS sits
    // lower than the organs' for the same peak (ADR 0287).
    const auto levels = check_family(u::SoundFamily::instruments);
    check_consistent(levels, 4, 8.0);
    for (const auto* group : {"organs", "choir"}) {
        std::vector<Measured> in;
        std::copy_if(levels.begin(), levels.end(), std::back_inserter(in),
                     [group](const Measured& m) { return m.group == group; });
        INFO(group);
        check_consistent(in, 2);
    }
}

TEST_CASE("factory sounds render: CHOIR AAH and CHOIR OOH peak at their vowel's formants", "[ui][sounds][render]")
{
    // The vowels' formants (ADR 0285): /a/ about 700, 1200 and 2600 Hz, /u/
    // about 300, 800 and 2300 Hz. Two measures:
    // - the EQs' curve (their summed EqEffect::response_db, on a 1/96 octave
    //   grid): each formant a peak of it within 10 % of its frequency;
    // - the render: a held C2 (note 48: harmonics 131 Hz apart, so the
    //   envelope is fine enough), after the swell, four windows' spectra
    //   summed. Each harmonic's level is the power within 0.3 f0 of it (the
    //   detuned pair, the vibrato and the REVERB spread it), with the SAW's
    //   own 1/k slope taken back: what the EQs, the filter and the room made
    //   of the source. Each formant is a peak of that envelope at the
    //   harmonic nearest it within 15 %, standing at least 4 dB above the
    //   envelope's lowest point between it and the next formant.
    // The peaks and the envelope are printed.
    struct Vowel {
        const char* name;
        std::array<double, 3> formants;
    };
    for (const Vowel v : {Vowel{"CHOIR AAH", {700.0, 1200.0, 2600.0}}, Vowel{"CHOIR OOH", {300.0, 800.0, 2300.0}}}) {
        const auto it = std::find_if(library().begin(), library().end(), [&](const auto& s) { return s.name == v.name; });
        REQUIRE(it != library().end());
        const auto& s = *it;
        INFO(v.name);
        CHECK(s.family == u::SoundFamily::instruments);
        CHECK(s.group == "choir");

        // The EQs' curve.
        const auto curve = [&s](double hz) {
            double r = 0.0;
            for (const auto& slot : s.fx.slots) {
                if (slot.type == e::EffectType::eq) {
                    e::EffectParams ep;
                    ep.values = slot.params;
                    r += e::EqEffect::response_db(ep, hz, rate, slot.mix);
                }
            }
            return r;
        };
        std::vector<double> grid_hz;
        for (double hz = 100.0; hz < 5000.0; hz *= std::exp2(1.0 / 96.0)) {
            grid_hz.push_back(hz);
        }
        std::vector<double> grid_db(grid_hz.size());
        std::transform(grid_hz.begin(), grid_hz.end(), grid_db.begin(), curve);
        for (std::size_t f = 0; f < v.formants.size(); ++f) {
            const double want = v.formants[f];
            std::size_t peak = 0;
            for (std::size_t i = 0; i < grid_hz.size(); ++i) {
                if (std::abs(grid_hz[i] - want) <= 0.15 * want && (peak == 0 || grid_db[i] > grid_db[peak])) {
                    peak = i;
                }
            }
            REQUIRE(peak > 0);
            REQUIRE(peak + 1 < grid_hz.size());
            const double next_hz = f + 1 < v.formants.size() ? v.formants[f + 1] : 5000.0;
            double dip = grid_db[peak];
            for (std::size_t i = peak; i < grid_hz.size() && grid_hz[i] < next_hz; ++i) {
                dip = std::min(dip, grid_db[i]);
            }
            std::printf("%-10s F%zu %4.0f Hz: the EQs' curve peaks at %4.0f Hz, %+5.1f dB, %4.1f dB over the dip above\n",
                        v.name, f + 1, want, grid_hz[peak], grid_db[peak], grid_db[peak] - dip);
            INFO("F" << f + 1 << " " << want << " Hz: the curve's peak at " << grid_hz[peak] << " Hz");
            CHECK(grid_db[peak] > grid_db[peak - 1]); // a peak, not the window's edge
            CHECK(grid_db[peak] > grid_db[peak + 1]);
            CHECK(std::abs(grid_hz[peak] - want) <= 0.10 * want);
            CHECK(grid_db[peak] - dip >= 4.0);
        }

        // The render.
        const auto b = render(s, {{48, onset, onset + 3.0}}, onset + 3.0);
        write_wav(s, b, "-c2");
        std::vector<double> p(fft_n / 2, 0.0);
        for (const double from : {1.2, 1.55, 1.9, 2.25}) {
            const auto w = spectrum(mono(b, from, fft_n));
            for (std::size_t i = 0; i < p.size(); ++i) {
                p[i] += w[i];
            }
        }
        const double f0 = fundamental(s, 48);
        const double bin_hz = rate / static_cast<double>(fft_n);
        std::vector<double> env{0.0}; // [k]: harmonic k's level, dB, the 1/k slope taken back
        for (int k = 1; k * f0 < 4500.0; ++k) {
            const auto lo = static_cast<std::size_t>((k - 0.3) * f0 / bin_hz);
            const auto hi = static_cast<std::size_t>((k + 0.3) * f0 / bin_hz);
            double sum = 0.0;
            for (std::size_t i = lo; i <= hi && i < p.size(); ++i) {
                sum += p[i];
            }
            env.push_back(db(sum) + 20.0 * std::log10(static_cast<double>(k)));
        }
        const double top = *std::max_element(env.begin() + 1, env.end());
        std::string line;
        for (std::size_t k = 1; k < env.size(); ++k) {
            char buf[32];
            std::snprintf(buf, sizeof buf, " %.0f:%.1f", static_cast<double>(k) * f0, env[k] - top);
            line += buf;
        }
        std::printf("%-10s envelope at C2 (Hz:dB)%s\n", v.name, line.c_str());
        INFO("envelope (Hz:dB)" << line);
        for (std::size_t f = 0; f < v.formants.size(); ++f) {
            const double want = v.formants[f];
            // The highest harmonic within 15 % of the formant.
            std::size_t peak = 0;
            for (std::size_t k = 1; k < env.size(); ++k) {
                if (std::abs(static_cast<double>(k) * f0 - want) <= 0.15 * want && (peak == 0 || env[k] > env[peak])) {
                    peak = k;
                }
            }
            REQUIRE(peak > 0);
            const bool local =
                (peak == 1 || env[peak] >= env[peak - 1]) && (peak + 1 >= env.size() || env[peak] >= env[peak + 1]);
            // The lowest point between it and the next formant (the last: up to the envelope's top).
            const double next_hz = f + 1 < v.formants.size() ? v.formants[f + 1] : 4500.0;
            double dip = env[peak];
            for (std::size_t k = peak + 1; k < env.size() && static_cast<double>(k) * f0 < next_hz; ++k) {
                dip = std::min(dip, env[k]);
            }
            std::printf("%-10s F%zu %4.0f Hz: the render peaks at %4.0f Hz, %5.1f dB, %4.1f dB over the dip above\n",
                        v.name, f + 1, want, static_cast<double>(peak) * f0, env[peak] - top, env[peak] - dip);
            INFO("F" << f + 1 << " " << want << " Hz: the render's peak at " << static_cast<double>(peak) * f0 << " Hz");
            CHECK(local);
            CHECK(env[peak] - dip >= 4.0);
        }
    }
}

TEST_CASE("factory sounds render: a legato phrase on the basses and leads glides, one voice, no clipping",
          "[ui][sounds][render]")
{
    // C3 held, E flat 3 over it (legato: GLIDE slides to it and C3 stops
    // sounding), then G3, then a C3 on its own.
    const std::vector<Note> phrase{{60, 0.05, 0.8}, {63, 0.4, 1.2}, {67, 1.1, 1.6}, {60, 1.8, 2.1}};
    std::size_t checked = 0;
    for (const auto& s : library()) {
        if (s.family != u::SoundFamily::basses && s.family != u::SoundFamily::leads) {
            continue;
        }
        const auto b = render(s, phrase, 2.6);
        write_wav(s, b, "-phrase");
        INFO(s.name);
        CHECK(peak_of(b) < 1.0);
        const double level = level_db(b, 0.05, 2.1);
        CHECK(level >= -18.0);
        CHECK(level <= -8.0);
        if (has_glide(s)) {
            // While C3 is still held, after the slide: E flat sounds, C3 doesn't.
            const auto x = mono(b, 0.6, 8192);
            const double at_c = pun::test::dft_magnitude(x, rate, fundamental(s, 60));
            const double at_eb = pun::test::dft_magnitude(x, rate, fundamental(s, 63));
            INFO("C " << at_c << ", E flat " << at_eb);
            CHECK(at_eb > 4.0 * at_c);
            ++checked;
        }
    }
    CHECK(checked >= 8);
}
