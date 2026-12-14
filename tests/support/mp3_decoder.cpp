// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// JUCE's software MP3 decoder, compiled here alone: the app is built without
// it (JUCE_USE_MP3AUDIOFORMAT is 0), so the class is in no other object. This
// file has no precompiled header (tests/CMakeLists.txt): the flag must come
// before JUCE's header.
#define JUCE_USE_MP3AUDIOFORMAT 1
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_formats/codecs/juce_MP3AudioFormat.cpp>

#include "support/mp3_decoder.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <memory>

namespace pun::test {

namespace {

using Bytes = std::vector<unsigned char>;

std::uint32_t big_endian(const Bytes& b, std::size_t at)
{
    return (std::uint32_t{b[at]} << 24) | (std::uint32_t{b[at + 1]} << 16) | (std::uint32_t{b[at + 2]} << 8) |
           std::uint32_t{b[at + 3]};
}

void read_tag(const Bytes& b, Mp3File& f)
{
    if (b.size() < 10 || b[0] != 'I' || b[1] != 'D' || b[2] != '3') {
        return;
    }
    const std::size_t size = (std::size_t{b[6]} << 21) | (std::size_t{b[7]} << 14) | (std::size_t{b[8]} << 7) | b[9];
    f.tag_bytes = std::min(b.size(), size + 10);
    for (std::size_t at = 10; at + 11 <= f.tag_bytes && b[at] != 0;) {
        const std::size_t n = big_endian(b, at + 4);
        const std::string name(b.begin() + static_cast<std::ptrdiff_t>(at), b.begin() + static_cast<std::ptrdiff_t>(at + 4));
        if (n < 1 || at + 10 + n > f.tag_bytes) {
            return;
        }
        // createStringFromData reads UTF-16 by its byte order mark.
        const auto* text = b.data() + at + 11;
        const auto s = b[at + 10] == 1 ? juce::String::createStringFromData(text, static_cast<int>(n - 1))
                                       : juce::String(reinterpret_cast<const char*>(text), n - 1);
        f.tag[name] = s.toStdString();
        at += 10 + n;
    }
}

void read_frames(const Bytes& b, Mp3File& f)
{
    constexpr int kbps[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    constexpr int rates[4] = {44100, 48000, 32000, 0};
    std::size_t at = f.tag_bytes;
    while (at + 4 <= b.size()) {
        // MPEG 1, layer III.
        if (b[at] != 0xff || (b[at + 1] & 0xfe) != 0xfa) {
            return;
        }
        Mp3File::Frame fr;
        fr.kbps = kbps[b[at + 2] >> 4];
        fr.rate = rates[(b[at + 2] >> 2) & 3];
        fr.channels = (b[at + 3] >> 6) == 3 ? 1 : 2;
        if (fr.kbps == 0 || fr.rate == 0) {
            return;
        }
        fr.bytes = static_cast<std::size_t>(144000 * fr.kbps / fr.rate + ((b[at + 2] >> 1) & 1));
        if (f.frames.empty()) {
            const std::size_t info = at + 4 + (fr.channels == 1 ? 17 : 32);
            if (info + 144 > b.size()) {
                return;
            }
            f.header_frames = big_endian(b, info + 8);
            f.header_bytes = big_endian(b, info + 12);
            const std::size_t d = info + 120 + 21; // after the flags, frames, bytes, TOC and quality
            f.delay = (b[d] << 4) | (b[d + 1] >> 4);
            f.padding = ((b[d + 1] & 15) << 8) | b[d + 2];
        }
        f.frames.push_back(fr);
        at += fr.bytes;
    }
    f.whole = at == b.size();
}

} // namespace

Mp3File read_mp3(const std::filesystem::path& path)
{
    Mp3File f;
    std::ifstream in(path, std::ios::binary);
    const Bytes b{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    read_tag(b, f);
    read_frames(b, f);

    juce::MP3AudioFormat format;
    const std::unique_ptr<juce::AudioFormatReader> reader(
        format.createReaderFor(new juce::MemoryInputStream(b.data(), b.size(), false), true));
    if (reader == nullptr) {
        return f;
    }
    f.rate = reader->sampleRate;
    const int n = static_cast<int>(f.header_frames) * 1152;
    juce::AudioBuffer<float> audio(2, n);
    audio.clear();
    (void)reader->read(&audio, 0, n, 0, true, true);
    constexpr int decoder_delay = 529; // any layer III decoder's
    const int from = f.delay + decoder_delay;
    const int length = n - f.delay - f.padding;
    for (int i = from; i < from + length; ++i) {
        f.l.push_back(i < n ? audio.getSample(0, i) : 0.0f);
        f.r.push_back(i < n ? audio.getSample(1, i) : 0.0f);
    }
    return f;
}

} // namespace pun::test
