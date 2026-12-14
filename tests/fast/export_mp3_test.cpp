// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// EXPORT's MP3 320 (issue #361, ADR 0386): the decoded file against the same
// export as WAV 32F (length, alignment, level, error) at every rate it is
// asked for; 320 kbps in every frame; LAME's header; the tag, with titles
// outside ASCII; NORMALIZE at -1 dBFS; one pass and two; the size estimate;
// samples no encoder expects; cancel and failures leaving nothing. Platform
// test.

#include "support/mp3_decoder.hpp"
#include "support/temp_path.hpp"

#include "mp3_encoder.hpp"

#include <pun/platform/export_writer.hpp>

#include <juce_audio_formats/juce_audio_formats.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <numbers>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace pun::platform;
using pun::test::Mp3File;
using pun::test::read_mp3;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("export-mp3");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

ExportSettings settings_in(const fs::path& folder, double source_rate, double rate = 0.0)
{
    ExportSettings s;
    s.folder = folder;
    s.set_name = "MY SET";
    s.stamp = ExportStamp{2026, 12, 14, 9, 5};
    s.source_rate = source_rate;
    s.format = {ExportType::mp3, ExportDepth::int24, rate};
    return s;
}

struct Stereo {
    std::vector<float> l, r;
};

// Something like music: a bass, a chord of saws with soft highs, a kick and
// a noise hat on the beats, different left and right.
Stereo music(double rate, double seconds)
{
    const auto n = static_cast<std::size_t>(rate * seconds);
    Stereo s{std::vector<float>(n), std::vector<float>(n)};
    std::uint32_t noise = 1;
    double hat_low = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / rate;
        const auto tone = [&](double hz) { return std::sin(2.0 * std::numbers::pi * hz * t); };
        const double beat = std::fmod(t, 0.5);
        double v[2] = {0.25 * tone(55.0), 0.25 * tone(55.0)};
        for (int h = 1; h <= 12; ++h) {
            v[0] += 0.06 / h * (tone(220.0 * h) + tone(329.6 * h));
            v[1] += 0.06 / h * (tone(277.2 * h) + tone(329.6 * h));
        }
        const double kick = 0.3 * std::exp(-beat * 18.0) * std::sin(2.0 * std::numbers::pi * 60.0 * beat);
        noise = noise * 1664525u + 1013904223u;
        const double white = static_cast<double>(noise >> 8) / 8388608.0 - 1.0;
        const double hat = 0.05 * std::exp(-std::fmod(t + 0.25, 0.5) * 40.0) * (white - hat_low);
        hat_low = white;
        s.l[i] = static_cast<float>(v[0] + kick + hat);
        s.r[i] = static_cast<float>(v[1] + kick + 0.5 * hat);
    }
    return s;
}

ExportResult run(const ExportSettings& s, const Stereo& a, float stem_scale = 0.5f)
{
    ExportWriter w(s);
    if (const auto r = w.begin(); !r) {
        return r;
    }
    Stereo b = a;
    for (auto* ch : {&b.l, &b.r}) {
        for (float& v : *ch) {
            v *= stem_scale;
        }
    }
    for (std::size_t at = 0; at < a.l.size(); at += 1000) {
        const std::size_t n = std::min<std::size_t>(1000, a.l.size() - at);
        for (std::size_t o = 0; o < w.outputs(); ++o) {
            const Stereo& from = o == 0 ? a : b;
            if (!w.write(o, from.l.data() + at, from.r.data() + at, n)) {
                return w.finish();
            }
        }
    }
    return w.finish();
}

Stereo read_wav(const fs::path& path)
{
    juce::WavAudioFormat wav;
    const std::unique_ptr<juce::AudioFormatReader> reader(
        wav.createReaderFor(new juce::FileInputStream(juce::File(juce::String(path.wstring().c_str()))), true));
    REQUIRE(reader != nullptr);
    const int n = static_cast<int>(reader->lengthInSamples);
    juce::AudioBuffer<float> b(2, n);
    REQUIRE(reader->read(&b, 0, n, 0, true, true));
    return {{b.getReadPointer(0), b.getReadPointer(0) + n}, {b.getReadPointer(1), b.getReadPointer(1) + n}};
}

double energy(const std::vector<float>& a)
{
    double sum = 0.0;
    for (const float v : a) {
        sum += static_cast<double>(v) * v;
    }
    return sum;
}

// The error's level under the reference's, in dB, with `b` read `lag` later.
double error_db(const std::vector<float>& reference, const std::vector<float>& b, int lag = 0)
{
    double error = 0.0;
    for (int i = 8; i + 8 < static_cast<int>(reference.size()); ++i) {
        const double d = static_cast<double>(b[static_cast<std::size_t>(i + lag)]) - reference[static_cast<std::size_t>(i)];
        error += d * d;
    }
    return 10.0 * std::log10(error / energy(reference));
}

double level_db(const std::vector<float>& a, const std::vector<float>& b)
{
    return 10.0 * std::log10(energy(a) / energy(b));
}

float peak_of(const std::vector<float>& l, const std::vector<float>& r)
{
    float p = 0.0f;
    for (const auto* ch : {&l, &r}) {
        for (const float v : *ch) {
            p = std::max(p, std::abs(v));
        }
    }
    return p;
}

std::size_t files_in(const fs::path& dir)
{
    const fs::recursive_directory_iterator it(dir);
    return static_cast<std::size_t>(std::distance(begin(it), end(it)));
}

std::vector<char> bytes_of(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// 320 kbps stereo frames at `rate` from the tag to the end of the file, as
// LAME's header says.
void check_frames(const Mp3File& f, int rate)
{
    CHECK(f.whole);
    REQUIRE(f.frames.size() > 1);
    const bool all = std::all_of(f.frames.begin(), f.frames.end(), [&](const Mp3File::Frame& fr) {
        return fr.kbps == 320 && fr.rate == rate && fr.channels == 2;
    });
    CHECK(all);
    CHECK(f.header_frames == f.frames.size() - 1);
    std::size_t bytes = 0;
    for (const auto& fr : f.frames) {
        bytes += fr.bytes;
    }
    CHECK(f.header_bytes == bytes);
    CHECK(f.delay == 576);
}

// Takes `room` bytes, then fails, as a full disk does.
class FullDisk final : public juce::OutputStream {
public:
    explicit FullDisk(std::size_t room) : room_(room) {}
    void flush() override {}
    bool setPosition(juce::int64) override { return true; }
    juce::int64 getPosition() override { return static_cast<juce::int64>(written_); }
    bool write(const void*, std::size_t bytes) override
    {
        written_ += bytes;
        return written_ <= room_;
    }

private:
    std::size_t room_;
    std::size_t written_ = 0;
};

} // namespace

TEST_CASE("export mp3: decoded, it is the render: length, alignment, level, a low error", "[export][mp3]")
{
    struct Case {
        double source, asked;
        int out;
    };
    for (const Case c : {Case{48000.0, 0.0, 48000}, Case{44100.0, 0.0, 44100}, Case{48000.0, 44100.0, 44100},
                         Case{44100.0, 48000.0, 48000}, Case{96000.0, 0.0, 48000}, Case{88200.0, 0.0, 44100},
                         Case{48000.0, 96000.0, 48000}}) {
        INFO("source " << c.source << ", asked " << c.asked);
        TempDir tmp;
        const Stereo a = music(c.source, 3.0);
        const auto s = settings_in(tmp.dir, c.source, c.asked);
        CHECK(export_rate(s.format, c.source) == c.out);
        const ExportResult res = run(s, a);
        REQUIRE(res);
        CHECK(res.mix == tmp.dir / "MY SET 2026-12-14 0905.mp3");
        CHECK(files_in(tmp.dir) == 1); // no .tmp left

        auto as_wav = s;
        as_wav.format = {ExportType::wav, ExportDepth::float32, static_cast<double>(c.out)};
        const ExportResult wav = run(as_wav, a);
        REQUIRE(wav);
        const Stereo reference = read_wav(wav.mix);

        const Mp3File f = read_mp3(res.mix);
        check_frames(f, c.out);
        CHECK(f.rate == c.out);
        CHECK(res.frames == static_cast<std::int64_t>(reference.l.size()));
        REQUIRE(f.l.size() == reference.l.size()); // the delay and padding taken off
        const double left = error_db(reference.l, f.l);
        const double right = error_db(reference.r, f.r);
        INFO("error " << left << " / " << right << " dB, level " << level_db(f.l, reference.l) << " / "
                      << level_db(f.r, reference.r) << " dB");
        CHECK(left < -30.0);
        CHECK(right < -30.0);
        CHECK(std::abs(level_db(f.l, reference.l)) < 0.05);
        CHECK(std::abs(level_db(f.r, reference.r)) < 0.05);
        // In place to the sample: one sample off either way is worse.
        CHECK(error_db(reference.l, f.l, 1) > left + 3.0);
        CHECK(error_db(reference.l, f.l, -1) > left + 3.0);
    }
}

TEST_CASE("export mp3: the same left and right come back the same", "[export][mp3]")
{
    TempDir tmp;
    Stereo a = music(48000.0, 1.0);
    a.r = a.l;
    const ExportResult res = run(settings_in(tmp.dir, 48000.0), a);
    REQUIRE(res);
    const Mp3File f = read_mp3(res.mix);
    check_frames(f, 48000);
    REQUIRE(f.l.size() == a.l.size());
    CHECK(error_db(a.l, f.l) < -30.0);
    CHECK(error_db(f.l, f.r) < -80.0);
}

TEST_CASE("export mp3: any length comes back, and the size estimate is exact to a frame", "[export][mp3]")
{
    for (const double rate : {44100.0, 48000.0}) {
        for (const std::size_t frames : {std::size_t{0}, std::size_t{1}, std::size_t{575}, std::size_t{576},
                                         std::size_t{577}, std::size_t{1152}, std::size_t{48000}, std::size_t{100001}}) {
            INFO(frames << " frames at " << rate);
            TempDir tmp;
            Stereo a = music(rate, 3.0);
            a.l.resize(frames);
            a.r.resize(frames);
            const auto s = settings_in(tmp.dir, rate);
            const ExportResult res = run(s, a);
            REQUIRE(res);
            const Mp3File f = read_mp3(res.mix);
            check_frames(f, static_cast<int>(rate));
            CHECK(f.l.size() == frames);
            if (frames > 0) {
                const auto bytes = static_cast<double>(fs::file_size(res.mix) - f.tag_bytes);
                const auto estimate = static_cast<double>(
                    estimate_export_bytes(static_cast<double>(frames) / rate, 2, s.format, rate, 0));
                CHECK(std::abs(bytes - estimate) <= 1045.0);
            }
        }
    }
    // 40,000 bytes a second, whatever the rate, for the mix and each stem.
    const ExportFormat mp3{ExportType::mp3, ExportDepth::int24, 0.0};
    for (const double rate : {44100.0, 48000.0, 88200.0, 96000.0}) {
        CHECK(std::abs(static_cast<double>(estimate_export_bytes(600.0, 2, mp3, rate, 0)) - 24.0e6) < 4000.0);
        CHECK(estimate_export_bytes(600.0, 2, mp3, rate, 3) == 4 * estimate_export_bytes(600.0, 2, mp3, rate, 0));
    }
    CHECK(estimate_export_bytes(0.0, 2, mp3, 48000.0, 0) == 0);
}

TEST_CASE("export mp3: the rates it goes out at", "[export][mp3]")
{
    const ExportFormat set{ExportType::mp3, ExportDepth::int24, 0.0};
    CHECK(export_rate(set, 44100.0) == 44100.0);
    CHECK(export_rate(set, 48000.0) == 48000.0);
    CHECK(export_rate(set, 88200.0) == 44100.0);
    CHECK(export_rate(set, 96000.0) == 48000.0);
    CHECK(export_rate(set, 176400.0) == 44100.0);
    CHECK(export_rate(set, 192000.0) == 48000.0);
    CHECK(export_rate(set, 32000.0) == 48000.0);
    CHECK(export_rate({ExportType::mp3, ExportDepth::int24, 44100.0}, 96000.0) == 44100.0);
    // The others keep any rate.
    CHECK(export_rate({ExportType::flac, ExportDepth::int24, 0.0}, 88200.0) == 88200.0);
    // No rate at all is refused as for the others.
    TempDir tmp;
    for (const double bad : {0.0, -1.0, 1.0e9}) {
        ExportWriter w(settings_in(tmp.dir / "exports", bad));
        CHECK(w.begin().reason == export_reason::bad_rate);
    }
    CHECK(files_in(tmp.dir) == 0);
}

TEST_CASE("export mp3: the tag holds the titles, the set as a stem's album", "[export][mp3]")
{
    const std::string set = "\xC3\x9Cn\xC3\xAF: \xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x8E\x9B?"; // accents, CJK, a symbol past U+FFFF
    const std::string track = "B\xC3\x81S \xD0\x91\xD0\xB0\xD1\x81";
    TempDir tmp;
    auto s = settings_in(tmp.dir, 48000.0);
    s.set_name = set;
    s.stems = {{ExportStem::Kind::track, 1, track}, {ExportStem::Kind::track, 2, ""}, {ExportStem::Kind::master, 0, ""}};
    const Stereo a = music(48000.0, 0.5);
    const ExportResult res = run(s, a);
    REQUIRE(res);
    REQUIRE(res.files.size() == 4);
    CHECK(files_in(tmp.dir) == 5); // and the stems' folder
    std::vector<Mp3File> f;
    for (const auto& p : res.files) {
        CHECK(p.extension() == ".mp3");
        f.push_back(read_mp3(p));
        check_frames(f.back(), 48000);
        CHECK(f.back().l.size() == a.l.size());
    }
    CHECK(f[0].tag.at("TIT2") == set); // as typed: only the file's name is made safe
    CHECK_FALSE(f[0].tag.contains("TALB"));
    CHECK(f[1].tag.at("TIT2") == track);
    CHECK(f[1].tag.at("TALB") == set);
    CHECK(f[2].tag.at("TIT2") == "02");
    CHECK(f[3].tag.at("TIT2") == "MASTER");
    CHECK(f[3].tag.at("TALB") == set);
    // The stems are half the mix.
    CHECK(std::abs(level_db(f[1].l, f[0].l) + 6.02) < 0.1);

    TempDir tmp2;
    auto untitled = settings_in(tmp2.dir, 44100.0);
    untitled.set_name.clear();
    const ExportResult res2 = run(untitled, a);
    REQUIRE(res2);
    CHECK(read_mp3(res2.mix).tag.at("TIT2") == "UNTITLED");
}

TEST_CASE("export mp3: NORMALIZE takes the mix to -1 dBFS, the stems by the same gain", "[export][mp3]")
{
    CHECK(export_normalize_target_db(ExportType::mp3) == -1.0);
    CHECK(export_normalize_target_db(ExportType::wav) == -0.3);
    CHECK(export_normalize_target_db(ExportType::flac) == -0.3);
    for (const double rate : {48000.0, 96000.0}) {
        TempDir tmp;
        auto s = settings_in(tmp.dir, rate);
        s.normalize = true;
        s.stems = {{ExportStem::Kind::track, 1, "KICK"}};
        const ExportResult res = run(s, music(rate, 2.0));
        REQUIRE(res);
        CHECK(std::abs(res.gain * res.peak - std::pow(10.0, -1.0 / 20.0)) < 1e-9);
        const Mp3File mix = read_mp3(res.files[0]);
        const double peak = 20.0 * std::log10(peak_of(mix.l, mix.r));
        INFO("decoded peak " << peak << " dBFS");
        CHECK(std::abs(peak + 1.0) < 0.3);
        CHECK(std::abs(level_db(read_mp3(res.files[1]).l, mix.l) + 6.02) < 0.1);
        CHECK(files_in(tmp.dir) == 3);
    }
}

TEST_CASE("export mp3: one pass writes the same bytes as two, and again", "[export][mp3]")
{
    std::vector<std::vector<char>> got;
    for (const bool two : {false, true, false}) {
        TempDir tmp;
        auto s = settings_in(tmp.dir, 96000.0);
        s.two_pass = two;
        const ExportResult res = run(s, music(96000.0, 1.0));
        REQUIRE(res);
        got.push_back(bytes_of(res.mix));
    }
    CHECK(got[0] == got[1]);
    CHECK(got[0] == got[2]);
}

TEST_CASE("export mp3: samples past full scale, infinite or not a number do no harm", "[export][mp3]")
{
    Stereo a = music(48000.0, 1.0);
    for (std::size_t i = 10000; i < 14000; ++i) {
        a.l[i] *= 20.0f;
        a.r[i] = i % 4 == 0   ? std::numeric_limits<float>::quiet_NaN()
                 : i % 4 == 1 ? std::numeric_limits<float>::infinity()
                 : i % 4 == 2 ? -std::numeric_limits<float>::max()
                              : 0.0f;
    }
    TempDir tmp;
    const ExportResult res = run(settings_in(tmp.dir, 48000.0), a);
    REQUIRE(res);
    const Mp3File f = read_mp3(res.mix);
    check_frames(f, 48000);
    REQUIRE(f.l.size() == a.l.size());
    const bool finite = std::all_of(f.r.begin(), f.r.end(), [](float v) { return std::isfinite(v); });
    CHECK(finite);
    CHECK(peak_of(f.l, f.r) < 3.0f);
    // The rest is untouched.
    const Stereo after{{a.l.begin() + 20000, a.l.end()}, {}};
    CHECK(error_db(after.l, {f.l.begin() + 20000, f.l.end()}) < -30.0);
}

TEST_CASE("export mp3: cancelled or dropped, it leaves nothing", "[export][mp3]")
{
    const Stereo a = music(48000.0, 3.0);
    TempDir tmp;
    {
        // While rendering, into a folder it made.
        auto s = settings_in(tmp.dir / "exports", 48000.0);
        s.stems = {{ExportStem::Kind::track, 1, "KICK"}};
        ExportWriter w(s);
        REQUIRE(w.begin());
        REQUIRE(w.write(0, a.l.data(), a.r.data(), 30000));
        w.cancel();
        CHECK_FALSE(w.write(1, a.l.data(), a.r.data(), 30000));
        CHECK(w.finish().reason == export_reason::cancelled);
        CHECK(files_in(tmp.dir) == 0);
    }
    {
        // In the second pass.
        auto s = settings_in(tmp.dir, 48000.0);
        s.normalize = true;
        ExportWriter* writer = nullptr;
        s.on_progress = [&](float) { writer->cancel(); };
        ExportWriter w(s);
        writer = &w;
        REQUIRE(w.begin());
        REQUIRE(w.write(0, a.l.data(), a.r.data(), a.l.size()));
        CHECK(w.finish().reason == export_reason::cancelled);
        CHECK(files_in(tmp.dir) == 0);
    }
    {
        ExportWriter w(settings_in(tmp.dir, 48000.0));
        REQUIRE(w.begin());
        REQUIRE(w.write(0, a.l.data(), a.r.data(), 30000));
        CHECK(files_in(tmp.dir) == 1);
    }
    CHECK(files_in(tmp.dir) == 0);
}

TEST_CASE("export mp3: a write that fails is reported and leaves nothing", "[export][mp3]")
{
    // The encoder says so wherever the disk fills up: in the tag, the audio,
    // the last frames.
    const Stereo a = music(48000.0, 1.0);
    const auto encodes = [&](std::size_t room) {
        FullDisk disk(room);
        Mp3Encoder e;
        return e.open(disk, 48000.0, "TITLE", "") && e.write(a.l.data(), a.r.data(), a.l.size()) && e.finish();
    };
    CHECK(encodes(1u << 20));
    for (const std::size_t room : {std::size_t{10}, std::size_t{100}, std::size_t{20000}, std::size_t{41000}}) {
        CHECK_FALSE(encodes(room));
    }

    // The second pass can't open its file: a folder took its name.
    TempDir tmp;
    auto s = settings_in(tmp.dir, 48000.0);
    s.normalize = true;
    ExportWriter w(s);
    const ExportResult begun = w.begin();
    REQUIRE(begun);
    REQUIRE(w.write(0, a.l.data(), a.r.data(), a.l.size()));
    auto blocked = begun.mix;
    blocked += ".tmp";
    fs::create_directory(blocked);
    CHECK(w.finish().reason == export_reason::cant_write);
    CHECK(files_in(tmp.dir) == 1); // the folder that was in the way
}
