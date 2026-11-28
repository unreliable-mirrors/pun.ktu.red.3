// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/sound_file.hpp>

#include <pun/engine/resampler.hpp>

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

namespace pun::platform {

namespace fs = std::filesystem;

namespace {

double ms_since(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

std::string lower_extension(const fs::path& path)
{
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); });
    return ext;
}

enum class Kind { wav, aiff, flac, ogg, none };

// Ogg Vorbis only for an import's samples (issue #198), not for a track's
// OPEN FILE... or a drop.
Kind kind_of(const fs::path& path, bool with_ogg = false)
{
    const std::string ext = lower_extension(path);
    if (with_ogg && (ext == ".ogg" || ext == ".oga")) {
        return Kind::ogg;
    }
    if (ext == ".wav" || ext == ".wave" || ext == ".bwf") {
        return Kind::wav;
    }
    if (ext == ".aif" || ext == ".aiff" || ext == ".aifc") {
        return Kind::aiff;
    }
    if (ext == ".flac") {
        return Kind::flac;
    }
    return Kind::none;
}

const char* kind_name(Kind k)
{
    switch (k) {
    case Kind::wav: return "WAV";
    case Kind::aiff: return "AIFF";
    case Kind::flac: return "FLAC";
    case Kind::ogg: return "OGG";
    case Kind::none: break;
    }
    return "?";
}

std::unique_ptr<juce::AudioFormat> make_format(Kind k)
{
    switch (k) {
    case Kind::wav: return std::make_unique<juce::WavAudioFormat>();
    case Kind::aiff: return std::make_unique<juce::AiffAudioFormat>();
    case Kind::flac: return std::make_unique<juce::FlacAudioFormat>();
    case Kind::ogg: return std::make_unique<juce::OggVorbisAudioFormat>();
    case Kind::none: break;
    }
    return nullptr;
}

// The file, with every read during decoding counted: a short read (fewer
// bytes than asked) or an empty one means the file ended before its audio.
class CountingStream final : public juce::InputStream {
public:
    explicit CountingStream(std::unique_ptr<juce::FileInputStream> in) : in_(std::move(in)) {}

    juce::int64 getTotalLength() override { return in_->getTotalLength(); }
    bool isExhausted() override
    {
        const bool at_end = in_->isExhausted();
        if (decoding && at_end) {
            ++asked_at_end; // libFLAC asks only when it needs more bytes
        }
        return at_end;
    }
    juce::int64 getPosition() override { return in_->getPosition(); }
    bool setPosition(juce::int64 pos) override { return in_->setPosition(pos); }
    int read(void* dest, int bytes) override
    {
        const int n = in_->read(dest, bytes);
        if (decoding && bytes > 0) {
            if (n <= 0) {
                ++empty_reads;
            } else if (n < bytes) {
                ++short_reads;
            }
        }
        return n;
    }

    bool decoding = false; // set once the header is read
    int short_reads = 0;
    int empty_reads = 0;
    int asked_at_end = 0;

private:
    std::unique_ptr<juce::FileInputStream> in_;
};

struct Opened {
    std::unique_ptr<juce::AudioFormatReader> reader;
    CountingStream* stream = nullptr; // owned by the reader
    Kind kind = Kind::none;
};

Opened open_as(const juce::File& file, Kind k)
{
    Opened out;
    auto in = std::make_unique<juce::FileInputStream>(file);
    if (in->failedToOpen()) {
        return out;
    }
    auto format = make_format(k);
    auto* stream = new CountingStream(std::move(in));
    // On success the reader owns the stream; on failure it is deleted.
    out.reader.reset(format->createReaderFor(stream, true));
    if (out.reader != nullptr) {
        out.stream = stream;
        out.kind = k;
    }
    return out;
}

// The sound's start, shape and errors as a file; ok false with `error` set.
LoadedSound decode(const fs::path& path, bool with_ogg)
{
    LoadedSound out;
    out.origin = SoundOrigin::file;
    out.snap = engine::TrimSnap::sixteenth; // SPEED 1x: the snap follows the mode (ADR 0112, 0149)
    out.path = path;
    out.name = path.filename().string();
    const std::string& name = out.name;

    const Kind by_name = kind_of(path, with_ogg);
    if (by_name == Kind::none) {
        out.error = "UNSUPPORTED FILE: " + name + (with_ogg ? " (WAV, AIFF, FLAC OR OGG ONLY)" : " (WAV, AIFF OR FLAC ONLY)");
        return out;
    }
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        out.error = "FILE MISSING: " + name;
        return out;
    }
    const auto file_size = static_cast<std::int64_t>(fs::file_size(path, ec));
    if (ec) {
        out.error = "CANNOT READ: " + name;
        return out;
    }
    const juce::File file(path.wstring().c_str());

    // The extension's format first, then the others.
    Opened opened = open_as(file, by_name);
    for (const Kind k : {Kind::wav, Kind::aiff, Kind::flac, Kind::ogg}) {
        if (opened.reader == nullptr && k != by_name && (k != Kind::ogg || with_ogg)) {
            opened = open_as(file, k);
        }
    }
    if (opened.reader == nullptr) {
        out.error = std::string("BROKEN FILE: ") + name + " (NOT A READABLE " + kind_name(by_name) + ")";
        return out;
    }
    juce::AudioFormatReader& reader = *opened.reader;
    out.format = kind_name(opened.kind);
    out.bits = reader.bitsPerSample;
    out.file_rate = reader.sampleRate;
    const auto channels = reader.numChannels;
    const auto frames = static_cast<std::int64_t>(reader.lengthInSamples);

    if (channels < 1 || reader.bitsPerSample == 0) {
        out.error = "BROKEN FILE: " + name + " (NO CHANNELS)";
        return out;
    }
    if (channels > engine::Sample::max_channels) {
        out.error = "UNSUPPORTED: " + name + " HAS " + std::to_string(channels) + " CHANNELS (MONO OR STEREO ONLY)";
        return out;
    }
    if (!std::isfinite(out.file_rate) || out.file_rate < 8000.0 || out.file_rate > 384000.0) {
        out.error = "UNSUPPORTED: " + name + " AT " + std::to_string(std::llround(out.file_rate)) + " HZ";
        return out;
    }
    if (frames <= 0) {
        out.error = "EMPTY FILE: " + name;
        return out;
    }
    // A PCM header that promises more audio than the file holds.
    const bool compressed = opened.kind == Kind::flac || opened.kind == Kind::ogg;
    if (!compressed) {
        const std::int64_t bytes = frames * static_cast<std::int64_t>(channels) * ((reader.bitsPerSample + 7) / 8);
        if (bytes > file_size) {
            out.error = "TRUNCATED FILE: " + name;
            return out;
        }
    }
    const double minutes = static_cast<double>(frames) / out.file_rate / 60.0;
    if (minutes > max_file_minutes) {
        out.error = "TOO LONG: " + name + " (" + std::to_string(static_cast<int>(std::ceil(minutes))) + " MIN, MAX " +
                    std::to_string(static_cast<int>(max_file_minutes)) + ")";
        return out;
    }

    std::vector<float> data[2];
    for (std::uint32_t c = 0; c < channels; ++c) {
        data[c].resize(static_cast<std::size_t>(frames));
    }
    opened.stream->decoding = true;
    constexpr std::int64_t chunk = 1 << 16;
    for (std::int64_t at = 0; at < frames; at += chunk) {
        const auto n = static_cast<int>(std::min(chunk, frames - at));
        std::array<float*, 2> dest{data[0].data() + at, channels > 1 ? data[1].data() + at : nullptr};
        if (!reader.read(dest.data(), static_cast<int>(channels), at, n)) {
            out.error = "BROKEN FILE: " + name + " (READ FAILED)";
            return out;
        }
    }
    // PCM readers read exactly the bytes a block needs: a short read is a cut.
    // libFLAC reads ahead (its last read is short in a whole file too), but
    // asks for the end of the file only when a frame needs more bytes.
    // libvorbis reads ahead and to the end in whole files too: an Ogg is
    // only refused when it can't be opened or read.
    const bool cut = opened.kind != Kind::ogg &&
                     (opened.stream->empty_reads > 0 ||
                      (opened.kind == Kind::flac ? opened.stream->asked_at_end > 0 : opened.stream->short_reads > 0));
    if (cut) {
        out.error = "TRUNCATED FILE: " + name;
        return out;
    }
    for (std::uint32_t c = 0; c < channels; ++c) {
        for (float& v : data[c]) {
            if (!std::isfinite(v)) {
                v = 0.0f; // a float file with NaN or inf: silence there, never into the voices
            }
        }
    }
    out.original = channels == 2 ? engine::Sample::make_stereo(out.file_rate, data[0], data[1])
                                 : engine::Sample::make_mono(out.file_rate, data[0]);
    out.ok = true;
    return out;
}

} // namespace

namespace detail {

std::shared_ptr<const engine::Sample> convert_to_rate(std::shared_ptr<const engine::Sample> sound, double engine_rate)
{
    if (sound == nullptr || !(engine_rate > 0.0) || std::abs(engine_rate - sound->sample_rate()) <= 1e-6) {
        return sound;
    }
    // The engine plays samples at its own rate: convert (ADR 0031).
    static const engine::SincTable table;
    const double step = sound->sample_rate() / engine_rate;
    std::vector<float> converted[2];
    for (std::uint32_t c = 0; c < sound->channel_count(); ++c) {
        converted[c] = engine::resample(
            std::span<const float>(sound->channel(c), static_cast<std::size_t>(sound->frames())), step, table);
    }
    return sound->channel_count() == 2 ? engine::Sample::make_stereo(engine_rate, converted[0], converted[1])
                                       : engine::Sample::make_mono(engine_rate, converted[0]);
}

} // namespace detail

void LoadedSound::apply_to(engine::SamplerZone& zone) const
{
    if (!ok || sound == nullptr) {
        return;
    }
    zone.source = sound;
    zone.sample = sound;
    zone.shape = shape;
    zone.shape_readout = engine::ShapeReadout{};
    zone.loop = engine::ZoneLoop{}; // a loop is frames of the old sound
    zone.root_key = root_note;                                  // the given root until detection lands
    zone.fine_tune_cents = root_cents == 0.0 ? 0.0 : -root_cents; // the sound is root_cents above it
}


void LoadedSound::apply_to(engine::SamplerZone& zone, engine::SoundSlot slot) const
{
    if (!ok || sound == nullptr) {
        return;
    }
    engine::SamplerSound s;
    s.source = sound;
    s.sample = sound;
    s.shape = shape;
    s.loop = engine::ZoneLoop{};                           // a loop is frames of the old sound
    s.root_key = root_note;                                // the given root until detection lands
    s.fine_tune_cents = root_cents == 0.0 ? 0.0 : -root_cents; // the sound is root_cents above it
    engine::set_sound(zone, slot, s);
}

bool is_sound_file(const fs::path& path) { return kind_of(path) != Kind::none; }

bool is_sample_file(const fs::path& path) { return kind_of(path, true) != Kind::none; }

namespace {

LoadedSound load(const fs::path& path, double engine_rate, double tempo_bpm, std::uint32_t beats_per_bar,
                 bool with_ogg)
{
    const auto start = std::chrono::steady_clock::now();
    LoadedSound out;
    try {
        out = decode(path, with_ogg);
        if (out.ok) {
            out.sound = detail::convert_to_rate(out.original, engine_rate);
            out.resampled = out.sound != out.original;
            // Not a take: the whole file, as is, at SPEED 1x (ADR 0149).
            const bool tempo_ok = tempo_bpm > 0.0 && std::isfinite(tempo_bpm) && beats_per_bar > 0;
            engine::SoundShape shape;
            shape.mode = engine::TimeMode::speed; // ADR 0149: SPEED 1x, the song tempo stored
            shape.speed = 1.0;
            shape.tempo_bpm = tempo_ok ? tempo_bpm : 120.0;
            shape.beats_per_bar = tempo_ok ? beats_per_bar : 4u;
            const double seconds = static_cast<double>(out.sound->frames()) / out.sound->sample_rate();
            shape.seconds = seconds;
            shape.bars = seconds * shape.tempo_bpm / (60.0 * static_cast<double>(shape.beats_per_bar));
            out.shape = shape;
            out.root_note = 60;
            out.root_cents = 0.0;
        }
    } catch (const std::exception& e) {
        out = LoadedSound{};
        out.origin = SoundOrigin::file;
        out.path = path;
        out.name = path.filename().string();
        out.error = "LOAD FAILED: " + out.name + ": " + e.what();
    } catch (...) {
        out = LoadedSound{};
        out.origin = SoundOrigin::file;
        out.path = path;
        out.name = path.filename().string();
        out.error = "LOAD FAILED: " + out.name;
    }
    if (!out.ok) {
        out.sound.reset();
        out.original.reset();
    }
    out.milliseconds = ms_since(start);
    return out;
}

} // namespace

LoadedSound load_sound_file(const fs::path& path, double engine_rate, double tempo_bpm, std::uint32_t beats_per_bar)
{
    return load(path, engine_rate, tempo_bpm, beats_per_bar, false);
}

LoadedSound load_sample_file(const fs::path& path, double engine_rate)
{
    return load(path, engine_rate, 120.0, 4, true);
}

LoadedSound reconvert_sound(const LoadedSound& loaded, const engine::SoundShape& shape, double engine_rate)
{
    const auto start = std::chrono::steady_clock::now();
    LoadedSound out = loaded;
    try {
        if (!loaded.ok || loaded.original == nullptr) {
            out.ok = false;
            out.sound.reset();
            out.error = "NOTHING TO CONVERT: " + loaded.name;
            return out;
        }
        const auto before = loaded.sound != nullptr ? loaded.sound->frames() : loaded.original->frames();
        out.sound = detail::convert_to_rate(loaded.original, engine_rate);
        out.resampled = out.sound != out.original;
        out.shape = shape;
        const auto after = out.sound->frames();
        const auto scale = [&](std::int64_t f) {
            if (f < 0 || before <= 0) {
                return f; // the end of the source stays the end
            }
            return std::clamp<std::int64_t>(
                std::llround(static_cast<double>(f) * static_cast<double>(after) / static_cast<double>(before)), 0,
                after);
        };
        out.shape.start = scale(shape.start);
        out.shape.end = scale(shape.end);
    } catch (const std::exception& e) {
        out.ok = false;
        out.sound.reset();
        out.error = "CONVERT FAILED: " + loaded.name + ": " + e.what();
    } catch (...) {
        out.ok = false;
        out.sound.reset();
        out.error = "CONVERT FAILED: " + loaded.name;
    }
    out.milliseconds = ms_since(start);
    return out;
}

} // namespace pun::platform
