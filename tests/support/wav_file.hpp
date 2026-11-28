// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// Minimal WAV writer and reader for offline-render inspection (issue #3).
// Test code only (the engine does no I/O); no JUCE.
//
// Writes canonical RIFF/WAVE: 32-bit IEEE float (format 3, with the `fact`
// chunk non-PCM formats need) or 16-bit PCM (format 1), interleaved,
// little-endian. The reader accepts what the writer produces (and other
// plain PCM-16 / float-32 files), skipping unknown chunks.

#include "support/audio_buffer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace pun::test {

enum class WavFormat { float32, pcm16 };

namespace wav_detail {

inline void put_u16(std::vector<unsigned char>& out, std::uint16_t v)
{
    out.push_back(static_cast<unsigned char>(v & 0xFF));
    out.push_back(static_cast<unsigned char>(v >> 8));
}

inline void put_u32(std::vector<unsigned char>& out, std::uint32_t v)
{
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<unsigned char>((v >> (8 * i)) & 0xFF));
    }
}

inline void put_tag(std::vector<unsigned char>& out, const char (&tag)[5])
{
    out.insert(out.end(), tag, tag + 4);
}

inline std::uint16_t get_u16(const unsigned char* p)
{
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

inline std::uint32_t get_u32(const unsigned char* p)
{
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

} // namespace wav_detail

// Encodes `buffer` as a complete WAV file image.
[[nodiscard]] inline std::vector<unsigned char> encode_wav(const AudioBuffer& buffer,
                                                           WavFormat format = WavFormat::float32)
{
    using namespace wav_detail;
    const auto channels = static_cast<std::uint16_t>(buffer.channel_count());
    const auto frames = static_cast<std::uint32_t>(buffer.frames());
    const auto rate = static_cast<std::uint32_t>(std::lround(buffer.sample_rate));
    const bool is_float = format == WavFormat::float32;
    const std::uint16_t bits = is_float ? 32 : 16;
    const auto block_align = static_cast<std::uint16_t>(channels * bits / 8);
    const std::uint32_t data_bytes = frames * block_align;
    const std::uint32_t fmt_bytes = is_float ? 18 : 16;
    const std::uint32_t fact_bytes = is_float ? 12 : 0; // "fact" + size + frame count

    std::vector<unsigned char> out;
    out.reserve(12 + 8 + fmt_bytes + fact_bytes + 8 + data_bytes + 1);
    put_tag(out, "RIFF");
    put_u32(out, 4 + (8 + fmt_bytes) + fact_bytes + (8 + data_bytes + (data_bytes & 1)));
    put_tag(out, "WAVE");

    put_tag(out, "fmt ");
    put_u32(out, fmt_bytes);
    put_u16(out, is_float ? 3 : 1); // WAVE_FORMAT_IEEE_FLOAT / WAVE_FORMAT_PCM
    put_u16(out, channels);
    put_u32(out, rate);
    put_u32(out, rate * block_align);
    put_u16(out, block_align);
    put_u16(out, bits);
    if (is_float) {
        put_u16(out, 0); // cbSize
        put_tag(out, "fact");
        put_u32(out, 4);
        put_u32(out, frames);
    }

    put_tag(out, "data");
    put_u32(out, data_bytes);
    for (std::uint32_t f = 0; f < frames; ++f) {
        for (std::uint16_t c = 0; c < channels; ++c) {
            const float s = buffer.channels[c][f];
            if (is_float) {
                std::uint32_t bitsv = 0;
                std::memcpy(&bitsv, &s, sizeof bitsv);
                put_u32(out, bitsv);
            } else {
                const float clamped = std::clamp(s, -1.0f, 1.0f);
                const auto v = static_cast<std::int16_t>(std::lround(clamped * 32767.0f));
                put_u16(out, static_cast<std::uint16_t>(v));
            }
        }
    }
    if (data_bytes & 1) {
        out.push_back(0); // RIFF chunks are word-aligned
    }
    return out;
}

inline void write_wav(const std::filesystem::path& path, const AudioBuffer& buffer,
                      WavFormat format = WavFormat::float32)
{
    const std::vector<unsigned char> bytes = encode_wav(buffer, format);
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        throw std::runtime_error("cannot open " + path.string() + " for writing");
    }
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        throw std::runtime_error("cannot write " + path.string());
    }
}

struct WavInfo {
    std::uint16_t format_tag = 0; // 1 = PCM, 3 = IEEE float
    std::uint16_t channels = 0;
    std::uint32_t sample_rate = 0;
    std::uint32_t byte_rate = 0;
    std::uint16_t block_align = 0;
    std::uint16_t bits_per_sample = 0;
    std::uint32_t riff_size = 0;      // as stored in the RIFF header
    std::uint32_t data_bytes = 0;
    std::uint32_t fact_frames = 0;    // 0 if there is no fact chunk
    std::uint64_t file_bytes = 0;
    AudioBuffer audio;
};

[[nodiscard]] inline WavInfo decode_wav(const std::vector<unsigned char>& bytes)
{
    using namespace wav_detail;
    auto fail = [](const char* what) { throw std::runtime_error(std::string("invalid WAV: ") + what); };
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 || std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        fail("no RIFF/WAVE header");
    }
    WavInfo info;
    info.file_bytes = bytes.size();
    info.riff_size = get_u32(bytes.data() + 4);
    bool have_fmt = false;
    bool have_data = false;
    std::size_t data_at = 0;
    std::size_t pos = 12;
    while (pos + 8 <= bytes.size()) {
        const unsigned char* chunk = bytes.data() + pos;
        const std::uint32_t size = get_u32(chunk + 4);
        if (pos + 8 + size > bytes.size()) {
            fail("chunk runs past the end of the file");
        }
        if (std::memcmp(chunk, "fmt ", 4) == 0) {
            if (size < 16) {
                fail("short fmt chunk");
            }
            info.format_tag = get_u16(chunk + 8);
            info.channels = get_u16(chunk + 10);
            info.sample_rate = get_u32(chunk + 12);
            info.byte_rate = get_u32(chunk + 16);
            info.block_align = get_u16(chunk + 20);
            info.bits_per_sample = get_u16(chunk + 22);
            have_fmt = true;
        } else if (std::memcmp(chunk, "fact", 4) == 0 && size >= 4) {
            info.fact_frames = get_u32(chunk + 8);
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            info.data_bytes = size;
            data_at = pos + 8;
            have_data = true;
        }
        pos += 8 + size + (size & 1);
    }
    if (!have_fmt || !have_data) {
        fail("missing fmt or data chunk");
    }
    const bool is_float = info.format_tag == 3 && info.bits_per_sample == 32;
    const bool is_pcm16 = info.format_tag == 1 && info.bits_per_sample == 16;
    if (!is_float && !is_pcm16) {
        fail("unsupported sample format");
    }
    if (info.channels == 0 || info.block_align != info.channels * info.bits_per_sample / 8) {
        fail("inconsistent block align");
    }
    const std::size_t frames = info.data_bytes / info.block_align;
    info.audio = AudioBuffer(static_cast<double>(info.sample_rate), info.channels, frames);
    const unsigned char* p = bytes.data() + data_at;
    for (std::size_t f = 0; f < frames; ++f) {
        for (std::uint16_t c = 0; c < info.channels; ++c) {
            if (is_float) {
                const std::uint32_t v = get_u32(p);
                float s = 0.0f;
                std::memcpy(&s, &v, sizeof s);
                info.audio.channels[c][f] = s;
                p += 4;
            } else {
                const auto v = static_cast<std::int16_t>(get_u16(p));
                info.audio.channels[c][f] = static_cast<float>(v) / 32767.0f;
                p += 2;
            }
        }
    }
    return info;
}

[[nodiscard]] inline WavInfo read_wav(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw std::runtime_error("cannot open " + path.string());
    }
    std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return decode_wav(bytes);
}

} // namespace pun::test
