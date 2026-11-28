// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// EXPORT (issue #159, ADR 0182, 0008): the export's file writer. Each
// format writes and reads back; the rate conversion; dither at 16-bit only;
// normalize over the whole export with the stems at the same gain; one
// pass and two give the same bytes; names, sanitising and clash numbering;
// cancel and failure leave nothing; the size estimate. Platform test.

#include "support/temp_path.hpp"

#include <pun/platform/export_resampler.hpp>
#include <pun/platform/export_writer.hpp>

#include <juce_audio_formats/juce_audio_formats.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <numbers>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace pun::platform;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("export");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

constexpr ExportStamp stamp{2026, 11, 26, 9, 5};

ExportSettings settings_in(const fs::path& folder, ExportFormat format)
{
    ExportSettings s;
    s.folder = folder;
    s.set_name = "MY SET";
    s.stamp = stamp;
    s.source_rate = 48000.0;
    s.format = format;
    return s;
}

std::vector<float> sine(double hz, double rate, std::size_t frames, double amp)
{
    std::vector<float> out(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        out[i] = static_cast<float>(amp * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate));
    }
    return out;
}

struct ReadBack {
    double rate = 0.0;
    int channels = 0;
    int bits = 0;
    bool is_float = false;
    std::vector<float> l, r;
};

ReadBack read_back(const fs::path& path)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(
        formats.createReaderFor(juce::File(juce::String(path.wstring().c_str()))));
    REQUIRE(reader != nullptr);
    ReadBack rb;
    rb.rate = reader->sampleRate;
    rb.channels = static_cast<int>(reader->numChannels);
    rb.bits = static_cast<int>(reader->bitsPerSample);
    rb.is_float = reader->usesFloatingPointData;
    const auto n = static_cast<int>(reader->lengthInSamples);
    juce::AudioBuffer<float> buf(rb.channels, n);
    REQUIRE(reader->read(&buf, 0, n, 0, true, true));
    rb.l.assign(buf.getReadPointer(0), buf.getReadPointer(0) + n);
    if (rb.channels > 1) {
        rb.r.assign(buf.getReadPointer(1), buf.getReadPointer(1) + n);
    }
    return rb;
}

std::vector<char> bytes_of(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Every file under `dir`, recursively.
std::vector<fs::path> files_under(const fs::path& dir)
{
    std::vector<fs::path> out;
    std::error_code ec;
    if (!fs::exists(dir, ec)) {
        return out;
    }
    for (const auto& e : fs::recursive_directory_iterator(dir)) {
        out.push_back(e.path());
    }
    return out;
}

// Writes `l`/`r` to every output, in blocks of 1000 frames.
void write_all(ExportWriter& w, const std::vector<float>& l, const std::vector<float>& r, float stem_scale = 0.5f)
{
    std::vector<float> sl(l.size()), sr(r.size());
    for (std::size_t i = 0; i < l.size(); ++i) {
        sl[i] = l[i] * stem_scale;
        sr[i] = r[i] * stem_scale;
    }
    for (std::size_t at = 0; at < l.size(); at += 1000) {
        const std::size_t n = std::min<std::size_t>(1000, l.size() - at);
        for (std::size_t o = 0; o < w.outputs(); ++o) {
            const auto& a = o == 0 ? l : sl;
            const auto& b = o == 0 ? r : sr;
            REQUIRE(w.write(o, a.data() + at, b.data() + at, n));
        }
    }
}

double peak_of(const ReadBack& rb)
{
    double p = 0.0;
    for (const float v : rb.l) {
        p = std::max(p, static_cast<double>(std::abs(v)));
    }
    for (const float v : rb.r) {
        p = std::max(p, static_cast<double>(std::abs(v)));
    }
    return p;
}

} // namespace

TEST_CASE("export writes each format and reads back", "[export]")
{
    struct Case {
        ExportType type;
        ExportDepth depth;
        int bits;
        bool is_float;
        double lsb;
    };
    const Case cases[] = {
        {ExportType::wav, ExportDepth::int16, 16, false, 1.0 / 32768.0},
        {ExportType::wav, ExportDepth::int24, 24, false, 1.0 / 8388608.0},
        {ExportType::wav, ExportDepth::float32, 32, true, 0.0},
        {ExportType::flac, ExportDepth::int16, 16, false, 1.0 / 32768.0},
        {ExportType::flac, ExportDepth::int24, 24, false, 1.0 / 8388608.0},
    };
    const auto l = sine(440.0, 48000, 4800, 0.8);
    const auto r = sine(1000.0, 48000, 4800, -0.3);
    for (const auto& c : cases) {
        TempDir tmp;
        ExportWriter w(settings_in(tmp.dir, {c.type, c.depth, 0.0}));
        REQUIRE(w.begin());
        for (std::size_t at = 0; at < l.size(); at += 512) {
            const std::size_t n = std::min<std::size_t>(512, l.size() - at);
            std::vector<float> lr(2 * n);
            for (std::size_t i = 0; i < n; ++i) {
                lr[2 * i] = l[at + i];
                lr[2 * i + 1] = r[at + i];
            }
            REQUIRE(w.write_interleaved(0, lr.data(), n)); // interleaved here, planar elsewhere
        }
        const ExportResult res = w.finish();
        REQUIRE(res);
        CHECK(res.mix == tmp.dir / (std::string("MY SET 2026-11-26 0905") + std::string(export_extension(c.type))));
        CHECK(res.frames == 4800);
        REQUIRE(fs::is_regular_file(res.mix));
        CHECK(files_under(tmp.dir).size() == 1); // no .tmp left

        const ReadBack rb = read_back(res.mix);
        CHECK(rb.rate == 48000.0);
        CHECK(rb.channels == 2);
        CHECK(rb.bits == c.bits);
        CHECK(rb.is_float == c.is_float);
        REQUIRE(rb.l.size() == 4800);
        // Within the quantisation: half an LSB, plus at 16-bit the dither's
        // +-1 LSB (TPDF), so 1.5 LSB.
        const double tolerance = c.bits == 16 ? 1.5 * c.lsb + 1e-9 : c.bits == 24 ? 0.5 * c.lsb + 1e-9 : 0.0;
        double worst = 0.0;
        for (std::size_t i = 0; i < 4800; ++i) {
            worst = std::max({worst, std::abs(static_cast<double>(rb.l[i]) - l[i]),
                              std::abs(static_cast<double>(rb.r[i]) - r[i])});
        }
        INFO("bits " << c.bits << ", worst error " << worst);
        CHECK(worst <= tolerance);
    }
}

TEST_CASE("export refuses FLAC at 32-bit float and leaves nothing", "[export]")
{
    TempDir tmp;
    ExportWriter w(settings_in(tmp.dir / "exports", {ExportType::flac, ExportDepth::float32, 0.0}));
    const ExportResult res = w.begin();
    CHECK_FALSE(res);
    CHECK(res.reason == export_reason::bad_format);
    CHECK_FALSE(fs::exists(tmp.dir / "exports"));
}

TEST_CASE("export converts the rate at the end", "[export]")
{
    for (const double to : {44100.0, 96000.0}) {
        TempDir tmp;
        auto s = settings_in(tmp.dir, {ExportType::wav, ExportDepth::float32, to});
        ExportWriter w(s);
        REQUIRE(w.begin());
        const auto l = sine(1000.0, 48000, 48000, 0.5);
        const auto r = sine(5000.0, 48000, 48000, 0.25);
        write_all(w, l, r);
        const ExportResult res = w.finish();
        REQUIRE(res);
        const ReadBack rb = read_back(res.mix);
        CHECK(rb.rate == to);
        CHECK(static_cast<std::int64_t>(rb.l.size()) == ExportResampler::output_frames(48000, 48000, to));
        CHECK(res.frames == static_cast<std::int64_t>(rb.l.size()));
        // The 1 kHz sine's level, in the middle: its peak is 0.5.
        float peak = 0.0f;
        for (std::size_t i = rb.l.size() / 4; i < rb.l.size() * 3 / 4; ++i) {
            peak = std::max(peak, std::abs(rb.l[i]));
        }
        CHECK(std::abs(20.0 * std::log10(peak / 0.5)) < 0.01);
        // Its frequency: zero crossings going up, one per cycle, over the middle half.
        int ups = 0;
        for (std::size_t i = rb.l.size() / 4 + 1; i < rb.l.size() * 3 / 4; ++i) {
            ups += rb.l[i - 1] < 0.0f && rb.l[i] >= 0.0f ? 1 : 0;
        }
        CHECK(std::abs(ups - 500) <= 1);
    }
}

TEST_CASE("export resampled output has no alias of content above the new Nyquist", "[export]")
{
    TempDir tmp;
    auto s = settings_in(tmp.dir, {ExportType::wav, ExportDepth::float32, 44100.0});
    s.source_rate = 96000.0;
    ExportWriter w(s);
    REQUIRE(w.begin());
    const auto l = sine(30000.0, 96000, 96000, 0.5); // would alias to 14.1 kHz
    write_all(w, l, l);
    const ExportResult res = w.finish();
    REQUIRE(res);
    const ReadBack rb = read_back(res.mix);
    double sum = 0.0;
    const std::size_t from = rb.l.size() / 4, n = rb.l.size() / 2;
    for (std::size_t i = from; i < from + n; ++i) {
        sum += static_cast<double>(rb.l[i]) * rb.l[i];
    }
    const double level = 20.0 * std::log10(std::sqrt(sum / static_cast<double>(n)) / (0.5 / std::sqrt(2.0)));
    INFO(level << " dB");
    CHECK(level < -110.0);
}

TEST_CASE("export dithers at 16-bit only", "[export]")
{
    const std::vector<float> silence(48000, 0.0f);
    for (const ExportType type : {ExportType::wav, ExportType::flac}) {
        for (const ExportDepth depth : {ExportDepth::int16, ExportDepth::int24, ExportDepth::float32}) {
            if (type == ExportType::flac && depth == ExportDepth::float32) {
                continue;
            }
            TempDir tmp;
            ExportWriter w(settings_in(tmp.dir, {type, depth, 0.0}));
            REQUIRE(w.begin());
            write_all(w, silence, silence);
            const ExportResult res = w.finish();
            REQUIRE(res);
            const ReadBack rb = read_back(res.mix);
            int nonzero = 0, outside = 0;
            double sum = 0.0;
            for (const auto* ch : {&rb.l, &rb.r}) {
                for (const float v : *ch) {
                    const double lsb = v * 32768.0;
                    nonzero += v != 0.0f ? 1 : 0;
                    outside += std::abs(lsb) > 1.0 + 1e-9 ? 1 : 0;
                    sum += lsb;
                }
            }
            INFO("type " << static_cast<int>(type) << ", depth " << static_cast<int>(depth) << ": " << nonzero
                         << " of 96000 nonzero");
            if (depth == ExportDepth::int16) {
                // TPDF of +-1 LSB, rounded: 0 three times in four, +-1 otherwise.
                CHECK(nonzero > 96000 * 0.22);
                CHECK(nonzero < 96000 * 0.28);
                CHECK(outside == 0);
                CHECK(std::abs(sum / 96000.0) < 0.01);
            } else {
                CHECK(nonzero == 0);
            }
        }
    }

    // A sine of 0.3 LSB at 16-bit: rounding alone gives silence; with the
    // dither it survives on average, at its level.
    TempDir tmp;
    ExportWriter w(settings_in(tmp.dir, {ExportType::wav, ExportDepth::int16, 0.0}));
    REQUIRE(w.begin());
    const auto quiet = sine(1000.0, 48000, 48000, 0.3 / 32768.0);
    write_all(w, quiet, quiet);
    const ExportResult res = w.finish();
    REQUIRE(res);
    const ReadBack rb = read_back(res.mix);
    double ys = 0.0, ss = 0.0;
    for (std::size_t i = 0; i < rb.l.size(); ++i) {
        const double s = std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(i) / 48000.0);
        ys += rb.l[i] * 32768.0 * s;
        ss += s * s;
    }
    const double amp = ys / ss; // in LSB
    INFO("fitted " << amp << " LSB");
    CHECK(std::abs(amp - 0.3) < 0.05);
}

TEST_CASE("export normalizes the mix's peak and gives the stems the same gain", "[export]")
{
    TempDir tmp;
    auto s = settings_in(tmp.dir, {ExportType::wav, ExportDepth::float32, 44100.0});
    s.normalize = true;
    s.stems = {{ExportStem::Kind::track, 1, "KICK"}, {ExportStem::Kind::master, 0, ""}};
    ExportWriter w(s);
    REQUIRE(w.begin());
    const auto l = sine(1000.0, 48000, 24000, 0.4);
    const auto r = sine(700.0, 48000, 24000, 0.2);
    write_all(w, l, r, 0.5f); // the stems at half the mix
    const ExportResult res = w.finish();
    REQUIRE(res);
    REQUIRE(res.files.size() == 3);
    CHECK(res.peak > 0.39);
    CHECK(res.peak < 0.41);
    const double target = std::pow(10.0, -0.3 / 20.0);
    CHECK(std::abs(res.gain - target / res.peak) < 1e-9);

    const ReadBack mix = read_back(res.files[0]);
    CHECK(std::abs(peak_of(mix) - target) < 1e-6); // the peak after the rate conversion
    for (std::size_t k = 1; k < 3; ++k) {
        const ReadBack stem = read_back(res.files[k]);
        REQUIRE(stem.l.size() == mix.l.size());
        double worst = 0.0;
        for (std::size_t i = 0; i < mix.l.size(); ++i) {
            worst = std::max(worst, std::abs(static_cast<double>(stem.l[i]) - 0.5 * mix.l[i]));
        }
        CHECK(worst < 1e-6); // the same gain: still half the mix
    }
    CHECK(files_under(tmp.dir).size() == 4); // the mix, the folder, two stems: no temp files

    // Normalize also raises a quiet mix; it can't be a gain on silence.
    TempDir tmp2;
    auto s2 = settings_in(tmp2.dir, {ExportType::wav, ExportDepth::int24, 0.0});
    s2.normalize = true;
    ExportWriter w2(s2);
    REQUIRE(w2.begin());
    const std::vector<float> zero(1000, 0.0f);
    write_all(w2, zero, zero);
    const ExportResult res2 = w2.finish();
    REQUIRE(res2);
    CHECK(res2.gain == 1.0);
}

TEST_CASE("export in one pass writes the same bytes as in two", "[export]")
{
    for (const ExportFormat format : {ExportFormat{ExportType::wav, ExportDepth::int16, 44100.0},
                                      ExportFormat{ExportType::flac, ExportDepth::int24, 0.0},
                                      ExportFormat{ExportType::wav, ExportDepth::float32, 96000.0}}) {
        const auto l = sine(440.0, 48000, 30000, 0.6);
        const auto r = sine(3000.0, 48000, 30000, 0.1);
        std::vector<std::vector<char>> got;
        for (const bool two : {false, true}) {
            TempDir tmp;
            auto s = settings_in(tmp.dir, format);
            s.two_pass = two;
            s.stems = {{ExportStem::Kind::return_a, 0, ""}};
            ExportWriter w(s);
            REQUIRE(w.begin());
            write_all(w, l, r);
            const ExportResult res = w.finish();
            REQUIRE(res);
            got.push_back(bytes_of(res.files[0]));
            got.push_back(bytes_of(res.files[1]));
        }
        CHECK(got[0] == got[2]);
        CHECK(got[1] == got[3]);
        CHECK(got[0] != got[1]);
    }
}

TEST_CASE("export names the files and the stems", "[export]")
{
    CHECK(export_base_name("MY SET", stamp) == "MY SET 2026-11-26 0905");
    CHECK(export_base_name("", stamp) == "UNTITLED 2026-11-26 0905");
    CHECK(export_base_name("a/b:c", ExportStamp{2027, 1, 2, 23, 59}) == "a_b_c 2027-01-02 2359");
    CHECK(export_stem_name({ExportStem::Kind::track, 1, "KICK"}) == "01 KICK");
    CHECK(export_stem_name({ExportStem::Kind::track, 12, "BASS?"}) == "12 BASS_");
    CHECK(export_stem_name({ExportStem::Kind::track, 3, "  "}) == "03");
    CHECK(export_stem_name({ExportStem::Kind::return_a, 0, ""}) == "RETURN A");
    CHECK(export_stem_name({ExportStem::Kind::return_b, 0, ""}) == "RETURN B");
    CHECK(export_stem_name({ExportStem::Kind::master, 0, ""}) == "MASTER");

    TempDir tmp;
    auto s = settings_in(tmp.dir, {ExportType::wav, ExportDepth::int24, 0.0});
    s.stems = {{ExportStem::Kind::track, 1, "KICK"},   {ExportStem::Kind::track, 2, "SNARE"},
               {ExportStem::Kind::return_a, 0, ""},    {ExportStem::Kind::return_b, 0, ""},
               {ExportStem::Kind::master, 0, ""}};
    ExportWriter w(s);
    REQUIRE(w.begin());
    const auto l = sine(100.0, 48000, 2000, 0.1);
    write_all(w, l, l);
    const ExportResult res = w.finish();
    REQUIRE(res);
    const fs::path folder = tmp.dir / "MY SET 2026-11-26 0905";
    CHECK(res.stems_folder == folder);
    CHECK(res.files == std::vector<fs::path>{tmp.dir / "MY SET 2026-11-26 0905.wav", folder / "01 KICK.wav",
                                             folder / "02 SNARE.wav", folder / "RETURN A.wav",
                                             folder / "RETURN B.wav", folder / "MASTER.wav"});
    for (const auto& f : res.files) {
        CHECK(fs::is_regular_file(f));
    }
}

TEST_CASE("export sanitises names for Windows", "[export]")
{
    CHECK(sanitize_file_name("KICK") == "KICK");
    CHECK(sanitize_file_name("a<b>c:d\"e/f\\g|h?i*j") == "a_b_c_d_e_f_g_h_i_j");
    CHECK(sanitize_file_name(std::string("tab\there\x01")) == "tab_here_");
    CHECK(sanitize_file_name("  lead and trail. . ") == "lead and trail");
    CHECK(sanitize_file_name("...") == "");
    CHECK(sanitize_file_name("CON") == "CON_");
    CHECK(sanitize_file_name("con.txt") == "con.txt_");
    CHECK(sanitize_file_name("Lpt9") == "Lpt9_");
    CHECK(sanitize_file_name("COM10") == "COM10");
    CHECK(sanitize_file_name("CONSOLE") == "CONSOLE");
    CHECK(sanitize_file_name(std::string(100, 'x')).size() == 64);
    CHECK(sanitize_file_name("abcdef", 4) == "abcd");
    CHECK(sanitize_file_name("ab   cd", 4) == "ab"); // cut, then the trailing spaces go
    // UTF-8 is cut at a character boundary: "é" is two bytes.
    CHECK(sanitize_file_name("ab\xC3\xA9", 3) == "ab");
    CHECK(sanitize_file_name("\xC3\xA9t\xC3\xA9") == "\xC3\xA9t\xC3\xA9");

    // A Unicode set name makes a real file.
    TempDir tmp;
    auto s = settings_in(tmp.dir, {ExportType::wav, ExportDepth::int16, 0.0});
    s.set_name = "caf\xC3\xA9: live?";
    ExportWriter w(s);
    REQUIRE(w.begin());
    const auto l = sine(100.0, 48000, 100, 0.1);
    write_all(w, l, l);
    const ExportResult res = w.finish();
    REQUIRE(res);
    CHECK(res.mix.filename() == fs::path(u8"caf\u00e9_ live_ 2026-11-26 0905.wav"));
    CHECK(fs::is_regular_file(res.mix));
}

TEST_CASE("export numbers a clash in the mix and the folder together", "[export]")
{
    TempDir tmp;
    const auto l = sine(100.0, 48000, 100, 0.1);
    auto s = settings_in(tmp.dir, {ExportType::wav, ExportDepth::int24, 0.0});
    s.stems = {{ExportStem::Kind::master, 0, ""}};

    const auto run = [&] {
        ExportWriter w(s);
        REQUIRE(w.begin());
        write_all(w, l, l);
        return w.finish();
    };
    const ExportResult a = run();
    const ExportResult b = run();
    REQUIRE(a);
    REQUIRE(b);
    CHECK(b.mix == tmp.dir / "MY SET 2026-11-26 0905 2.wav");
    CHECK(b.stems_folder == tmp.dir / "MY SET 2026-11-26 0905 2");
    CHECK(fs::is_regular_file(b.stems_folder / "MASTER.wav"));

    // A folder of the next name alone (no mix file) also counts.
    fs::create_directory(tmp.dir / "MY SET 2026-11-26 0905 3");
    const ExportResult c = run();
    REQUIRE(c);
    CHECK(c.mix == tmp.dir / "MY SET 2026-11-26 0905 4.wav");
    CHECK(c.stems_folder == tmp.dir / "MY SET 2026-11-26 0905 4");

    // A mix's file alone, too; and another format's file doesn't.
    std::ofstream(tmp.dir / "MY SET 2026-11-26 0905 5.wav") << "x";
    std::ofstream(tmp.dir / "MY SET 2026-11-26 0905 6.flac") << "x";
    const ExportResult d = run();
    REQUIRE(d);
    CHECK(d.mix == tmp.dir / "MY SET 2026-11-26 0905 6.wav");

    // Two stems of one name.
    s.stems = {{ExportStem::Kind::track, 1, "PAD"}, {ExportStem::Kind::track, 1, "PAD"}};
    const ExportResult e = run();
    REQUIRE(e);
    CHECK(e.files[1].filename() == "01 PAD.wav");
    CHECK(e.files[2].filename() == "01 PAD 2.wav");
}

TEST_CASE("export picks the default folder", "[export]")
{
    const fs::path docs = fs::path("C:/Users/someone/Documents");
    CHECK(default_export_folder(fs::path("D:/music/sets/live.punset"), docs) == fs::path("D:/music/sets/exports"));
    CHECK(default_export_folder({}, docs) == docs / "pun.ktu.red.3" / "exports");
    const fs::path real = default_export_folder({});
    CHECK(real.filename() == "exports");
    CHECK(real.parent_path().filename() == "pun.ktu.red.3");
}

TEST_CASE("export cancelled while writing leaves nothing", "[export]")
{
    TempDir tmp;
    const fs::path folder = tmp.dir / "exports";
    auto s = settings_in(folder, {ExportType::flac, ExportDepth::int16, 44100.0});
    s.stems = {{ExportStem::Kind::track, 1, "KICK"}, {ExportStem::Kind::master, 0, ""}};
    ExportWriter w(s);
    REQUIRE(w.begin());
    CHECK(files_under(folder).size() == 4); // the stems folder and three .tmp files
    const auto l = sine(100.0, 48000, 5000, 0.1);
    REQUIRE(w.write(0, l.data(), l.data(), l.size()));
    w.cancel();
    CHECK_FALSE(w.write(1, l.data(), l.data(), l.size()));
    const ExportResult res = w.finish();
    CHECK_FALSE(res);
    CHECK(res.reason == export_reason::cancelled);
    CHECK_FALSE(fs::exists(folder)); // made by the export, so gone too
    CHECK(files_under(tmp.dir).empty());
}

TEST_CASE("export cancelled during the second pass leaves nothing", "[export]")
{
    TempDir tmp;
    auto s = settings_in(tmp.dir, {ExportType::wav, ExportDepth::int24, 0.0});
    s.normalize = true;
    s.stems = {{ExportStem::Kind::track, 1, "KICK"}, {ExportStem::Kind::master, 0, ""}};
    ExportWriter* writer = nullptr;
    std::vector<float> seen;
    s.on_progress = [&](float p) {
        seen.push_back(p);
        if (p > 0.5f) {
            writer->cancel();
        }
    };
    ExportWriter w(s);
    writer = &w;
    REQUIRE(w.begin());
    const auto l = sine(100.0, 48000, 200000, 0.1);
    write_all(w, l, l);
    const ExportResult res = w.finish();
    CHECK_FALSE(res);
    CHECK(res.reason == export_reason::cancelled);
    REQUIRE_FALSE(seen.empty());
    CHECK(seen.back() > 0.5f);
    CHECK(seen.back() < 1.0f);
    CHECK(std::is_sorted(seen.begin(), seen.end()));
    CHECK(files_under(tmp.dir).empty());
}

TEST_CASE("export progress and cancel from another thread", "[export]")
{
    TempDir tmp;
    auto s = settings_in(tmp.dir, {ExportType::wav, ExportDepth::int16, 0.0});
    s.normalize = true;
    ExportWriter w(s);
    REQUIRE(w.begin());
    const auto l = sine(100.0, 48000, 100000, 0.1);
    write_all(w, l, l);

    // A watcher reads the progress while the worker finishes: it only goes up.
    std::atomic<bool> stop{false};
    std::atomic<bool> monotonic{true};
    std::thread watcher([&] {
        float last = 0.0f;
        while (!stop.load()) {
            const float p = w.progress();
            if (p < last || p < 0.0f || p > 1.0f) {
                monotonic = false;
            }
            last = p;
            std::this_thread::yield();
        }
    });
    const ExportResult res = w.finish();
    stop = true;
    watcher.join();
    REQUIRE(res);
    CHECK(monotonic.load());
    CHECK(w.progress() == 1.0f);

    // cancel() from another thread before finish: the export stops.
    TempDir tmp2;
    ExportWriter w2(settings_in(tmp2.dir, {ExportType::wav, ExportDepth::int16, 0.0}));
    REQUIRE(w2.begin());
    std::thread([&] { w2.cancel(); }).join();
    CHECK(w2.cancelled());
    CHECK_FALSE(w2.write(0, l.data(), l.data(), 100));
    CHECK(w2.finish().reason == export_reason::cancelled);
    CHECK(files_under(tmp2.dir).empty());
}

TEST_CASE("export dropped before finishing leaves nothing", "[export]")
{
    TempDir tmp;
    {
        auto s = settings_in(tmp.dir, {ExportType::wav, ExportDepth::int24, 0.0});
        s.normalize = true;
        s.stems = {{ExportStem::Kind::master, 0, ""}};
        ExportWriter w(s);
        REQUIRE(w.begin());
        const auto l = sine(100.0, 48000, 1000, 0.1);
        write_all(w, l, l);
        CHECK_FALSE(files_under(tmp.dir).empty());
    }
    CHECK(files_under(tmp.dir).empty());
}

TEST_CASE("export failures leave nothing", "[export]")
{
    // A file where the folder should be.
    TempDir tmp;
    std::ofstream(tmp.dir / "blocked") << "x";
    ExportWriter w(settings_in(tmp.dir / "blocked" / "exports", {ExportType::wav, ExportDepth::int24, 0.0}));
    const ExportResult res = w.begin();
    CHECK_FALSE(res);
    CHECK(res.reason == export_reason::cant_make_folder);
    CHECK_FALSE(w.write(0, nullptr, nullptr, 0));
    CHECK(w.finish().reason == export_reason::cant_make_folder);

    // A file appears under the mix's name while rendering: nothing is
    // replaced, and the stems already finished are removed again.
    TempDir tmp2;
    auto s = settings_in(tmp2.dir, {ExportType::wav, ExportDepth::int24, 0.0});
    s.stems = {{ExportStem::Kind::track, 1, "KICK"}, {ExportStem::Kind::master, 0, ""}};
    ExportWriter w2(s);
    const ExportResult begun = w2.begin();
    REQUIRE(begun);
    const auto l = sine(100.0, 48000, 1000, 0.1);
    write_all(w2, l, l);
    std::ofstream(begun.mix) << "someone else's";
    const ExportResult res2 = w2.finish();
    CHECK_FALSE(res2);
    CHECK(res2.reason == export_reason::file_exists);
    CHECK(files_under(tmp2.dir) == std::vector<fs::path>{begun.mix});
    std::ifstream in(begun.mix);
    std::string text;
    std::getline(in, text);
    CHECK(text == "someone else's");

    // finish() without begin().
    ExportWriter w3(settings_in(tmp2.dir, {}));
    CHECK(w3.finish().reason == export_reason::not_started);
}

TEST_CASE("export estimates the files' size", "[export]")
{
    // WAV: exact, header and samples, for the mix and each stem.
    for (const ExportDepth depth : {ExportDepth::int16, ExportDepth::int24, ExportDepth::float32}) {
        for (const double rate : {0.0, 44100.0}) {
            TempDir tmp;
            const ExportFormat format{ExportType::wav, depth, rate};
            auto s = settings_in(tmp.dir, format);
            s.stems = {{ExportStem::Kind::return_a, 0, ""}, {ExportStem::Kind::master, 0, ""}};
            ExportWriter w(s);
            REQUIRE(w.begin());
            const auto l = sine(100.0, 48000, 48000, 0.1); // one second
            write_all(w, l, l);
            const ExportResult res = w.finish();
            REQUIRE(res);
            std::uint64_t actual = 0;
            for (const auto& f : res.files) {
                actual += fs::file_size(f);
            }
            CHECK(estimate_export_bytes(1.0, 2, format, 48000.0, 2) == actual);
        }
    }
    // 60 s of 48 kHz 24-bit stereo: 17.28 MB of samples per file.
    const ExportFormat wav24{ExportType::wav, ExportDepth::int24, 0.0};
    CHECK(estimate_export_bytes(60.0, 2, wav24, 48000.0, 0) == 17280000 + wav_header_bytes);
    CHECK(estimate_export_bytes(60.0, 2, wav24, 48000.0, 3) == 4 * (17280000 + wav_header_bytes));
    CHECK(estimate_export_bytes(60.0, 1, {ExportType::wav, ExportDepth::int16, 96000.0}, 48000.0, 0) ==
          11520000 + wav_header_bytes);
    // FLAC: the stated share of the PCM size.
    CHECK(estimate_export_bytes(60.0, 2, {ExportType::flac, ExportDepth::int24, 0.0}, 48000.0, 1) ==
          2 * static_cast<std::uint64_t>(17280000 * flac_size_ratio));
    CHECK(estimate_export_bytes(0.0, 2, wav24, 48000.0, 0) == 0);
}
