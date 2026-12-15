// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/opus_decoder.hpp"

#include <ogg/ogg.h>
#include <opus.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>

namespace pun::test {

namespace {

using Bytes = std::vector<unsigned char>;

std::uint32_t le32(const unsigned char* p)
{
    return std::uint32_t{p[0]} | (std::uint32_t{p[1]} << 8) | (std::uint32_t{p[2]} << 16) | (std::uint32_t{p[3]} << 24);
}

int le16(const unsigned char* p) { return p[0] | (p[1] << 8); }

bool read_head(const ogg_packet& p, OpusFile& f)
{
    if (p.bytes < 19 || std::memcmp(p.packet, "OpusHead", 8) != 0) {
        return false;
    }
    f.version = p.packet[8];
    f.channels = p.packet[9];
    f.pre_skip = le16(p.packet + 10);
    f.input_rate = le32(p.packet + 12);
    f.output_gain = static_cast<std::int16_t>(le16(p.packet + 16));
    f.mapping_family = p.packet[18];
    return true;
}

bool read_tags(const ogg_packet& p, OpusFile& f)
{
    const auto size = static_cast<std::size_t>(p.bytes);
    if (size < 16 || std::memcmp(p.packet, "OpusTags", 8) != 0) {
        return false;
    }
    std::size_t at = 8;
    const auto text = [&](std::string& out) {
        if (at + 4 > size) {
            return false;
        }
        const std::size_t n = le32(p.packet + at);
        at += 4;
        if (n > size - at) {
            return false;
        }
        out.assign(reinterpret_cast<const char*>(p.packet + at), n);
        at += n;
        return true;
    };
    if (!text(f.vendor) || at + 4 > size) {
        return false;
    }
    const std::uint32_t count = le32(p.packet + at);
    at += 4;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::string comment;
        if (!text(comment)) {
            return false;
        }
        const auto eq = comment.find('=');
        std::string name = comment.substr(0, eq);
        std::transform(name.begin(), name.end(), name.begin(),
                       [](char c) { return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c; });
        f.tags[name] = eq == std::string::npos ? std::string() : comment.substr(eq + 1);
    }
    return true;
}

struct Decoder {
    OpusDecoder* d = nullptr;
    ~Decoder()
    {
        if (d != nullptr) {
            opus_decoder_destroy(d);
        }
    }
};

} // namespace

OpusFile read_opus(const std::filesystem::path& path)
{
    OpusFile f;
    std::ifstream in(path, std::ios::binary);
    const Bytes bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};

    ogg_sync_state sync;
    ogg_sync_init(&sync);
    char* buffer = ogg_sync_buffer(&sync, static_cast<long>(bytes.size()));
    std::copy(bytes.begin(), bytes.end(), buffer);
    ogg_sync_wrote(&sync, static_cast<long>(bytes.size()));

    ogg_stream_state stream;
    bool stream_open = false;
    bool lost = false;
    bool ended = false;
    std::size_t page_bytes = 0;
    std::size_t header_packets = 0;
    std::vector<float> decoded;
    Decoder dec;
    std::vector<float> pcm(5760 * 2);

    for (;;) {
        ogg_page page;
        const int got = ogg_sync_pageout(&sync, &page);
        if (got == 0) {
            break;
        }
        if (got < 0) {
            lost = true;
            continue;
        }
        ++f.pages;
        page_bytes += static_cast<std::size_t>(page.header_len + page.body_len);
        if (!stream_open) {
            f.serial = static_cast<std::uint32_t>(ogg_page_serialno(&page));
            ogg_stream_init(&stream, ogg_page_serialno(&page));
            stream_open = true;
        }
        if (ended || static_cast<std::uint32_t>(ogg_page_serialno(&page)) != f.serial ||
            ogg_stream_pagein(&stream, &page) != 0) {
            lost = true;
            continue;
        }
        if (ogg_page_eos(&page) != 0) {
            ended = true;
            f.last_granule = ogg_page_granulepos(&page);
        }
        ogg_packet packet;
        int out = 0;
        while ((out = ogg_stream_packetout(&stream, &packet)) != 0) {
            if (out < 0) {
                lost = true;
                continue;
            }
            if (header_packets == 0) {
                ++header_packets;
                if (!read_head(packet, f) || f.channels < 1 || f.channels > 2) {
                    lost = true;
                    break;
                }
                int error = 0;
                dec.d = opus_decoder_create(48000, f.channels, &error);
                if (error != OPUS_OK) {
                    lost = true;
                }
                continue;
            }
            if (header_packets == 1) {
                ++header_packets;
                if (!read_tags(packet, f)) {
                    lost = true;
                }
                continue;
            }
            if (dec.d == nullptr) {
                lost = true;
                continue;
            }
            ++f.packets;
            f.audio_bytes += static_cast<std::size_t>(packet.bytes);
            if (opus_packet_get_nb_channels(packet.packet) == 2) {
                ++f.stereo_packets;
            }
            if (opus_packet_get_bandwidth(packet.packet) == OPUS_BANDWIDTH_FULLBAND) {
                ++f.fullband_packets;
            }
            const int n = opus_decode_float(dec.d, packet.packet, static_cast<opus_int32>(packet.bytes), pcm.data(),
                                            5760, 0);
            if (n < 0) {
                lost = true;
                continue;
            }
            for (int i = 0; i < n; ++i) {
                const float l = pcm[static_cast<std::size_t>(i * f.channels)];
                decoded.push_back(l);
                decoded.push_back(f.channels == 2 ? pcm[static_cast<std::size_t>(i * 2 + 1)] : l);
            }
        }
    }
    if (stream_open) {
        ogg_stream_clear(&stream);
    }
    ogg_sync_clear(&sync);

    f.whole = !lost && ended && header_packets == 2 && page_bytes == bytes.size();
    // The pre-skip dropped, the end at the last granule position.
    const std::int64_t frames = static_cast<std::int64_t>(decoded.size() / 2);
    const std::int64_t end = std::clamp<std::int64_t>(f.last_granule, 0, frames);
    for (std::int64_t i = f.pre_skip; i < end; ++i) {
        f.l.push_back(decoded[static_cast<std::size_t>(2 * i)]);
        f.r.push_back(decoded[static_cast<std::size_t>(2 * i + 1)]);
    }
    return f;
}

} // namespace pun::test
