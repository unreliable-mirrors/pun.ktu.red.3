// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/export_writer.hpp>

#include "mp3_encoder.hpp"
#include "opus_encoder.hpp"

#include <pun/platform/app_folders.hpp>
#include <pun/platform/export_resampler.hpp>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace pun::platform {

namespace fs = std::filesystem;

namespace {

constexpr std::size_t block_frames = 1 << 15; // the second pass's and the writers' block
constexpr int channel_count = 2;
constexpr std::uint64_t dither_seed = 0x9e3779b97f4a7c15ULL;

juce::File to_juce(const fs::path& path) { return juce::File(juce::String(path.wstring().c_str())); }

fs::path from_utf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

fs::path with_suffix(fs::path p, const char* suffix)
{
    p += suffix;
    return p;
}

bool path_exists(const fs::path& p)
{
    std::error_code ec;
    return fs::exists(p, ec);
}

void remove_file(const fs::path& p)
{
    std::error_code ec;
    if (!p.empty() && fs::is_regular_file(p, ec)) {
        fs::remove(p, ec);
    }
}

// TPDF dither, +-1 LSB: the sum of two uniform draws (splitmix64).
class Dither {
public:
    explicit Dither(std::uint64_t seed = 0) : state_(seed) {}
    double next() { return uniform() + uniform() - 1.0; }

private:
    double uniform()
    {
        std::uint64_t z = (state_ += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        z ^= z >> 31;
        return static_cast<double>(z >> 11) * (1.0 / 9007199254740992.0); // [0, 1)
    }
    std::uint64_t state_;
};

// A sample as a left-justified 32-bit integer of `bits` bits (JUCE's int
// writers take the top bits), rounded, with `dither` LSBs added, clipped.
int quantise(float x, int bits, double dither)
{
    if (std::isnan(x)) {
        x = 0.0f;
    }
    const double full = bits == 16 ? 32768.0 : 8388608.0;
    double v = std::floor(static_cast<double>(x) * full + dither + 0.5);
    v = std::clamp(v, -full, full - 1.0);
    return static_cast<int>(v) * (bits == 16 ? 65536 : 256);
}

// Forwards to a stream the caller keeps, so its status can be checked
// after JUCE's writer (which owns and deletes its stream) has finished the
// header.
class Forwarding final : public juce::OutputStream {
public:
    explicit Forwarding(juce::FileOutputStream& to) : to_(to) {}
    void flush() override { to_.flush(); }
    bool setPosition(juce::int64 p) override { return to_.setPosition(p); }
    juce::int64 getPosition() override { return to_.getPosition(); }
    bool write(const void* data, size_t bytes) override { return to_.write(data, bytes); }

private:
    juce::FileOutputStream& to_;
};

// A final file being written (WAV or FLAC through JUCE, MP3 through LAME, Opus
// through libopusenc).
class FinalFile {
public:
    bool open(const fs::path& path, const ExportFormat& format, double rate, const std::string& title,
              const std::string& album)
    {
        bits_ = export_bits(format.depth);
        is_float_ = format.depth == ExportDepth::float32;
        file_ = std::make_unique<juce::FileOutputStream>(to_juce(path));
        if (!file_->openedOk()) {
            return false;
        }
        if (format.type == ExportType::mp3) {
            mp3_ = std::make_unique<Mp3Encoder>();
            return mp3_->open(*file_, rate, title, album);
        }
        if (format.type == ExportType::opus) {
            opus_ = std::make_unique<OpusFileEncoder>();
            return opus_->open(*file_, rate, export_opus_kbps(format), title, album);
        }
        std::unique_ptr<juce::OutputStream> stream = std::make_unique<Forwarding>(*file_);
        auto options = juce::AudioFormatWriterOptions{}
                           .withSampleRate(rate)
                           .withNumChannels(channel_count)
                           .withBitsPerSample(bits_)
                           .withSampleFormat(is_float_ ? juce::AudioFormatWriterOptions::SampleFormat::floatingPoint
                                                       : juce::AudioFormatWriterOptions::SampleFormat::integral);
        if (format.type == ExportType::flac) {
            juce::FlacAudioFormat flac;
            writer_ = flac.createWriterFor(stream, options);
        } else {
            juce::WavAudioFormat wav;
            writer_ = wav.createWriterFor(stream, options);
        }
        return writer_ != nullptr;
    }

    // `frames` frames times `gain`, quantised (16-bit: with dither; MP3, Opus: not).
    bool write(const float* left, const float* right, std::size_t frames, float gain, Dither& dither)
    {
        if (writer_ == nullptr && mp3_ == nullptr && opus_ == nullptr) {
            return false;
        }
        const float* in[2] = {left, right};
        for (std::size_t at = 0; at < frames; at += block_frames) {
            const std::size_t n = std::min(block_frames, frames - at);
            for (int c = 0; c < channel_count; ++c) {
                floats_[c].resize(n);
                for (std::size_t i = 0; i < n; ++i) {
                    floats_[c][i] = in[c][at + i] * gain;
                }
            }
            bool ok = false;
            if (mp3_ != nullptr) {
                ok = mp3_->write(floats_[0].data(), floats_[1].data(), n);
            } else if (opus_ != nullptr) {
                ok = opus_->write(floats_[0].data(), floats_[1].data(), n);
            } else if (is_float_) {
                const float* chans[3] = {floats_[0].data(), floats_[1].data(), nullptr};
                ok = writer_->writeFromFloatArrays(chans, channel_count, static_cast<int>(n));
            } else {
                for (int c = 0; c < channel_count; ++c) {
                    ints_[c].resize(n);
                }
                for (std::size_t i = 0; i < n; ++i) {
                    for (int c = 0; c < channel_count; ++c) {
                        const double d = bits_ == 16 ? dither.next() : 0.0;
                        ints_[c][i] = quantise(floats_[c][i], bits_, d);
                    }
                }
                const int* chans[3] = {ints_[0].data(), ints_[1].data(), nullptr};
                ok = writer_->write(chans, static_cast<int>(n));
            }
            if (!ok) {
                return false;
            }
        }
        return true;
    }

    // Finishes the header and closes the file. False if anything failed.
    bool close()
    {
        if (file_ == nullptr) {
            return false;
        }
        const bool encoded = (mp3_ == nullptr || mp3_->finish()) && (opus_ == nullptr || opus_->finish());
        mp3_.reset();
        opus_.reset();
        writer_.reset();
        file_->flush();
        const bool ok = encoded && file_->getStatus().wasOk();
        file_.reset();
        return ok;
    }

    void abandon()
    {
        mp3_.reset();
        opus_.reset();
        writer_.reset();
        file_.reset();
    }

private:
    std::unique_ptr<juce::FileOutputStream> file_;
    std::unique_ptr<juce::AudioFormatWriter> writer_;
    std::unique_ptr<Mp3Encoder> mp3_; // MP3: instead of writer_
    std::unique_ptr<OpusFileEncoder> opus_; // Opus: instead of writer_
    std::array<std::vector<float>, 2> floats_;
    std::array<std::vector<int>, 2> ints_;
    int bits_ = 24;
    bool is_float_ = false;
};

// Trims leading spaces and trailing dots and spaces.
std::string trimmed(std::string s)
{
    while (!s.empty() && (s.back() == ' ' || s.back() == '.')) {
        s.pop_back();
    }
    const auto first = s.find_first_not_of(' ');
    return first == std::string::npos ? std::string() : s.substr(first);
}

bool reserved_device_name(const std::string& name)
{
    std::string stem = name.substr(0, name.find('.'));
    while (!stem.empty() && stem.back() == ' ') {
        stem.pop_back();
    }
    for (char& c : stem) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL") {
        return true;
    }
    return stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '1' &&
           stem[3] <= '9';
}

std::string two_digits(int n)
{
    char buf[16];
    std::snprintf(buf, sizeof buf, "%02d", n);
    return buf;
}

} // namespace

struct ExportWriter::Output {
    fs::path final_path; // the finished file
    fs::path tmp_path;   // the final format, until the rename
    fs::path raw_path;   // the first pass's floats (two passes)
    std::string title;   // MP3 and Opus tags: the set's name, or a stem's track
    std::string album;   // MP3 and Opus tags: for a stem, the set's name
    std::unique_ptr<ExportResampler> resampler;
    FinalFile file;
    std::ofstream raw;
    Dither dither;
    std::int64_t frames = 0; // at the output rate
    float peak = 0.0f;
    bool renamed = false;
};

// ---- names, sizes, folders ------------------------------------------------------

ExportStamp ExportStamp::now()
{
    const auto t = juce::Time::getCurrentTime();
    return ExportStamp{t.getYear(), t.getMonth() + 1, t.getDayOfMonth(), t.getHours(), t.getMinutes()};
}

std::string_view export_extension(ExportType type)
{
    switch (type) {
    case ExportType::flac: return ".flac";
    case ExportType::mp3: return ".mp3";
    case ExportType::opus: return ".opus";
    case ExportType::wav: break;
    }
    return ".wav";
}

double export_normalize_target_db(ExportType type) noexcept
{
    return type == ExportType::mp3 || type == ExportType::opus ? mp3_normalize_db : export_normalize_db;
}

int export_bits(ExportDepth depth)
{
    switch (depth) {
    case ExportDepth::int16: return 16;
    case ExportDepth::int24: return 24;
    case ExportDepth::float32: return 32;
    }
    return 24;
}

int export_opus_kbps(const ExportFormat& format) noexcept
{
    return format.kbps == 0 ? opus_default_kbps : format.kbps;
}

double export_rate(const ExportFormat& format, double source_rate)
{
    if (format.type == ExportType::opus) {
        return opus_rate;
    }
    const double rate = format.rate > 0.0 ? format.rate : source_rate;
    if (format.type != ExportType::mp3 || !(rate > 0.0) || rate > 768000.0) {
        return rate;
    }
    return std::llround(rate) % 44100 == 0 ? 44100.0 : 48000.0;
}

std::uint64_t estimate_export_bytes(double seconds, int channels, const ExportFormat& format, double source_rate,
                                    int stems)
{
    const double rate = export_rate(format, source_rate);
    if (!(seconds > 0.0) || !(rate > 0.0) || channels <= 0) {
        return 0;
    }
    const auto frames = static_cast<std::uint64_t>(std::ceil(seconds * std::round(rate)));
    const std::uint64_t pcm = frames * static_cast<std::uint64_t>(channels) *
                              static_cast<std::uint64_t>(export_bits(format.depth) / 8);
    std::uint64_t per_file = 0;
    if (format.type == ExportType::opus) {
        // The bit rate over the length (VBR: the encoder's average), the
        // Ogg pages' headers (about one page a second) and the two header
        // packets with libopusenc's comment padding.
        const double audio = static_cast<double>(frames) / std::round(rate);
        per_file = static_cast<std::uint64_t>(
            std::llround(audio * (export_opus_kbps(format) * 1000.0 / 8.0 + opus_page_bytes_per_second)) +
            opus_header_bytes);
    } else if (format.type == ExportType::mp3) {
        // LAME's header frame, then the audio with the encoder's delay (576)
        // and at least as much padding, in whole frames of 1152.
        const std::uint64_t count = 1 + (frames + 2 * 576 + 1151) / 1152;
        per_file = static_cast<std::uint64_t>(
            std::llround(static_cast<double>(count) * 1152.0 * (mp3_kbps * 1000 / 8) / std::round(rate)));
    } else if (format.type == ExportType::flac) {
        per_file = static_cast<std::uint64_t>(std::llround(static_cast<double>(pcm) * flac_size_ratio));
    } else {
        per_file = wav_header_bytes + pcm + (pcm & 1);
    }
    return per_file * static_cast<std::uint64_t>(1 + std::max(0, stems));
}

std::string sanitize_file_name(std::string_view name, std::size_t max_bytes)
{
    std::string s;
    s.reserve(name.size());
    for (const char ch : name) {
        const auto c = static_cast<unsigned char>(ch);
        const bool bad = c < 32 || c == 127 || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '/' ||
                         ch == '\\' || ch == '|' || ch == '?' || ch == '*';
        s.push_back(bad ? '_' : ch);
    }
    s = trimmed(std::move(s));
    if (s.size() > max_bytes) {
        std::size_t cut = max_bytes;
        // Back to the start of a UTF-8 character (not a continuation byte).
        while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) {
            --cut;
        }
        s = trimmed(s.substr(0, cut));
    }
    if (!s.empty() && reserved_device_name(s)) {
        s += '_';
    }
    return s;
}

std::string export_base_name(std::string_view set_name, const ExportStamp& stamp)
{
    std::string set = sanitize_file_name(set_name, 80);
    if (set.empty()) {
        set = "UNTITLED";
    }
    char when[64];
    std::snprintf(when, sizeof when, " %04d-%02d-%02d %02d%02d", stamp.year, stamp.month, stamp.day, stamp.hour,
                  stamp.minute);
    return set + when;
}

std::string export_stem_name(const ExportStem& stem)
{
    switch (stem.kind) {
    case ExportStem::Kind::master: return "MASTER";
    case ExportStem::Kind::track: break;
    }
    const std::string name = sanitize_file_name(stem.name, 64);
    const std::string number = two_digits(std::max(0, stem.track));
    return name.empty() ? number : number + " " + name;
}

fs::path default_export_folder(const fs::path& set_path, const fs::path& documents)
{
    if (!set_path.empty()) {
        return set_path.parent_path() / "exports";
    }
    return documents / "pun.ktu.red.3" / "exports";
}

fs::path default_export_folder(const fs::path& set_path)
{
    // Issue #274: an untitled set's exports go to app_folders.hpp's exports folder.
    return set_path.empty() ? app_folder(AppFolder::exports) : default_export_folder(set_path, fs::path{});
}

// ---- the writer -------------------------------------------------------------------

ExportWriter::ExportWriter(ExportSettings settings) : settings_(std::move(settings)) {}

ExportWriter::~ExportWriter()
{
    if (begun_ && !done_ && !failed_) {
        clean_up();
    }
}

ExportResult ExportWriter::fail(std::string_view reason)
{
    failed_ = true;
    clean_up();
    result_.ok = false;
    result_.reason = std::string(reason);
    return result_;
}

void ExportWriter::clean_up()
{
    for (auto& o : outputs_) {
        o->file.abandon();
        if (o->raw.is_open()) {
            o->raw.close();
        }
        remove_file(o->tmp_path);
        remove_file(o->raw_path);
        if (o->renamed) {
            remove_file(o->final_path);
            o->renamed = false;
        }
    }
    std::error_code ec;
    if (!made_stems_.empty()) {
        fs::remove(made_stems_, ec); // only if empty: nothing of anyone else's goes
    }
    if (!made_exports_.empty()) {
        fs::remove(made_exports_, ec);
    }
}

ExportResult ExportWriter::begin()
{
    if (begun_) {
        return result_;
    }
    begun_ = true;
    converted_.resize(channel_count);
    const bool flac = settings_.format.type == ExportType::flac;
    if (flac && settings_.format.depth == ExportDepth::float32) {
        return fail(export_reason::bad_format);
    }
    if (settings_.format.type == ExportType::opus &&
        std::find(std::begin(opus_kbps), std::end(opus_kbps), export_opus_kbps(settings_.format)) == std::end(opus_kbps)) {
        return fail(export_reason::bad_bit_rate);
    }
    const double out_rate = output_rate();
    if (!(settings_.source_rate > 0.0) || settings_.source_rate > 768000.0 || !(out_rate > 0.0) || out_rate > 768000.0) {
        return fail(export_reason::bad_rate);
    }

    try {
        std::error_code ec;
        const fs::path folder = settings_.folder;
        if (!fs::is_directory(folder, ec)) {
            if (!fs::create_directories(folder, ec) || ec) {
                return fail(export_reason::cant_make_folder);
            }
            made_exports_ = folder;
        }

        // The name: the mix's file, its .tmp and the stems folder all free.
        const std::string base = settings_.base_name.empty() ? export_base_name(settings_.set_name, settings_.stamp)
                                                             : settings_.base_name;
        const std::string ext(export_extension(settings_.format.type));
        std::string name;
        if (settings_.overwrite) {
            name = base; // issue #469: replaced, not numbered
        }
        for (int n = 1; name.empty() && n < 10000; ++n) {
            const std::string candidate = n == 1 ? base : base + " " + std::to_string(n);
            const fs::path mix = folder / from_utf8(candidate + ext);
            if (!path_exists(mix) && !path_exists(with_suffix(mix, ".tmp")) && !path_exists(folder / from_utf8(candidate))) {
                name = candidate;
                break;
            }
        }
        if (name.empty()) {
            return fail(export_reason::file_exists);
        }
        result_.mix = folder / from_utf8(name + ext);

        std::vector<fs::path> finals{result_.mix};
        if (!settings_.stems.empty()) {
            const fs::path stems = folder / from_utf8(name);
            if (settings_.overwrite && fs::is_directory(stems, ec)) {
                // issue #469: an existing stems folder is kept (not ours to remove)
            } else if (!fs::create_directory(stems, ec) || ec) {
                return fail(export_reason::cant_make_folder);
            } else {
                made_stems_ = stems;
            }
            result_.stems_folder = stems;
            std::vector<std::string> taken;
            for (const auto& stem : settings_.stems) {
                const std::string own = export_stem_name(stem);
                std::string file = own;
                for (int n = 2; std::find(taken.begin(), taken.end(), file) != taken.end(); ++n) {
                    file = own + " " + std::to_string(n);
                }
                taken.push_back(file);
                finals.push_back(stems / from_utf8(file + ext));
            }
        }

        const bool resample = std::llround(out_rate) != std::llround(settings_.source_rate);
        const bool two_pass = settings_.normalize || settings_.two_pass;
        for (std::size_t i = 0; i < finals.size(); ++i) {
            auto o = std::make_unique<Output>();
            o->final_path = finals[i];
            o->tmp_path = with_suffix(finals[i], ".tmp");
            o->dither = Dither(dither_seed + i);
            const std::string set = settings_.set_name.empty() ? "UNTITLED" : settings_.set_name;
            if (i == 0) {
                o->title = set;
            } else {
                const ExportStem& stem = settings_.stems[i - 1];
                const bool named = stem.kind == ExportStem::Kind::track && !stem.name.empty();
                o->title = named ? stem.name : export_stem_name(stem);
                o->album = set;
            }
            if (resample) {
                o->resampler = std::make_unique<ExportResampler>(settings_.source_rate, out_rate, channel_count);
            }
            outputs_.push_back(std::move(o));
            Output& out = *outputs_.back();
            remove_file(out.tmp_path); // a stale one (JUCE's file stream would append)
            if (two_pass) {
                out.raw_path = with_suffix(finals[i], ".f32.tmp");
                remove_file(out.raw_path);
                out.raw.open(out.raw_path, std::ios::binary | std::ios::trunc);
                if (!out.raw) {
                    return fail(export_reason::cant_write);
                }
            } else if (!out.file.open(out.tmp_path, settings_.format, out_rate, out.title, out.album)) {
                return fail(export_reason::cant_write);
            }
        }
        result_.ok = true;
        return result_;
    } catch (...) {
        return fail(export_reason::cant_write);
    }
}

bool ExportWriter::consume(Output& o, const float* left, const float* right, std::size_t frames)
{
    for (std::size_t i = 0; i < frames; ++i) {
        o.peak = std::max({o.peak, std::abs(left[i]), std::abs(right[i])});
    }
    o.frames += static_cast<std::int64_t>(frames);
    if (o.raw.is_open()) {
        raw_block_.resize(frames * 2);
        for (std::size_t i = 0; i < frames; ++i) {
            raw_block_[2 * i] = left[i];
            raw_block_[2 * i + 1] = right[i];
        }
        o.raw.write(reinterpret_cast<const char*>(raw_block_.data()),
                    static_cast<std::streamsize>(raw_block_.size() * sizeof(float)));
        if (!o.raw) {
            fail(export_reason::cant_write);
            return false;
        }
        return true;
    }
    if (!o.file.write(left, right, frames, 1.0f, o.dither)) {
        fail(export_reason::cant_write);
        return false;
    }
    return true;
}

bool ExportWriter::write(std::size_t output, const float* left, const float* right, std::size_t frames)
{
    if (!begun_ || failed_ || done_ || output >= outputs_.size()) {
        return false;
    }
    if (cancelled()) {
        fail(export_reason::cancelled);
        return false;
    }
    try {
        Output& o = *outputs_[output];
        if (o.resampler == nullptr) {
            return consume(o, left, right, frames);
        }
        for (auto& c : converted_) {
            c.clear();
        }
        const float* in[2] = {left, right};
        o.resampler->push(in, frames, converted_);
        return consume(o, converted_[0].data(), converted_[1].data(), converted_[0].size());
    } catch (...) {
        fail(export_reason::cant_write);
        return false;
    }
}

bool ExportWriter::write_interleaved(std::size_t output, const float* left_right, std::size_t frames)
{
    scratch_l_.resize(frames);
    scratch_r_.resize(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        scratch_l_[i] = left_right[2 * i];
        scratch_r_[i] = left_right[2 * i + 1];
    }
    return write(output, scratch_l_.data(), scratch_r_.data(), frames);
}

ExportResult ExportWriter::finish()
{
    if (!begun_) {
        ExportResult r;
        r.reason = std::string(export_reason::not_started);
        return r;
    }
    if (failed_ || done_) {
        return result_;
    }
    if (cancelled()) {
        return fail(export_reason::cancelled);
    }
    try {
        // The rest of the rate conversion, and the first pass's files closed.
        for (auto& op : outputs_) {
            Output& o = *op;
            if (o.resampler != nullptr) {
                for (auto& c : converted_) {
                    c.clear();
                }
                o.resampler->finish(converted_);
                if (!consume(o, converted_[0].data(), converted_[1].data(), converted_[0].size())) {
                    return result_;
                }
            }
            if (o.raw.is_open()) {
                o.raw.close();
                if (o.raw.fail()) {
                    return fail(export_reason::cant_write);
                }
            } else if (!o.file.close()) {
                return fail(export_reason::cant_write);
            }
        }

        const Output& mix = *outputs_.front();
        result_.peak = mix.peak;
        result_.frames = mix.frames;
        result_.gain = 1.0;
        if (settings_.normalize && mix.peak > 0.0f) {
            result_.gain = std::pow(10.0, export_normalize_target_db(settings_.format.type) / 20.0) / static_cast<double>(mix.peak);
        }

        // The second pass: the gain and dither, into the final format.
        if (!mix.raw_path.empty()) {
            const auto gain = static_cast<float>(result_.gain);
            std::int64_t total = 0;
            for (const auto& o : outputs_) {
                total += o->frames;
            }
            std::int64_t done = 0;
            std::vector<float> block(block_frames * 2), left(block_frames), right(block_frames);
            for (auto& op : outputs_) {
                Output& o = *op;
                std::ifstream in(o.raw_path, std::ios::binary);
                if (!in || !o.file.open(o.tmp_path, settings_.format, output_rate(), o.title, o.album)) {
                    in.close(); // or Windows keeps the file
                    return fail(export_reason::cant_write);
                }
                for (std::int64_t at = 0; at < o.frames;) {
                    if (cancelled()) {
                        in.close();
                        return fail(export_reason::cancelled);
                    }
                    const auto n = static_cast<std::size_t>(std::min<std::int64_t>(block_frames, o.frames - at));
                    in.read(reinterpret_cast<char*>(block.data()), static_cast<std::streamsize>(n * 2 * sizeof(float)));
                    if (!in) {
                        in.close();
                        return fail(export_reason::cant_write);
                    }
                    for (std::size_t i = 0; i < n; ++i) {
                        left[i] = block[2 * i];
                        right[i] = block[2 * i + 1];
                    }
                    if (!o.file.write(left.data(), right.data(), n, gain, o.dither)) {
                        in.close();
                        return fail(export_reason::cant_write);
                    }
                    at += static_cast<std::int64_t>(n);
                    done += static_cast<std::int64_t>(n);
                    const float p =
                        total > 0 ? static_cast<float>(static_cast<double>(done) / static_cast<double>(total)) : 1.0f;
                    progress_.store(p, std::memory_order_relaxed);
                    if (settings_.on_progress) {
                        settings_.on_progress(p);
                    }
                }
                in.close();
                if (!o.file.close()) {
                    return fail(export_reason::cant_write);
                }
                remove_file(o.raw_path);
            }
        }

        if (cancelled()) {
            return fail(export_reason::cancelled);
        }
        // The renames: the stems first, the mix last. An existing file is
        // never replaced, but with `overwrite` (issue #469).
        for (std::size_t k = 0; k < outputs_.size(); ++k) {
            Output& o = *outputs_[(k + 1) % outputs_.size()];
            std::error_code ec;
            if (path_exists(o.final_path)) {
                if (!settings_.overwrite || !fs::is_regular_file(o.final_path, ec)) {
                    return fail(export_reason::file_exists);
                }
                if (!fs::remove(o.final_path, ec) || ec) { // issue #469: --overwrite
                    return fail(export_reason::cant_rename);
                }
            }
            fs::rename(o.tmp_path, o.final_path, ec);
            if (ec) {
                return fail(export_reason::cant_rename);
            }
            o.renamed = true;
        }
        for (const auto& o : outputs_) {
            result_.files.push_back(o->final_path);
        }
        done_ = true;
        progress_.store(1.0f, std::memory_order_relaxed);
        result_.ok = true;
        result_.reason.clear();
        return result_;
    } catch (...) {
        return fail(export_reason::cant_write);
    }
}

} // namespace pun::platform
