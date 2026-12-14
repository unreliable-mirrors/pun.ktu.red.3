// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "mp3_encoder.hpp"

#include <pun/platform/export_writer.hpp>

#include <lame.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>

namespace pun::platform {

namespace {

constexpr std::size_t chunk_frames = 1152 * 8;
// lame.h: the most bytes a call can give is 1.25 x samples + 7200, and the
// flush needs 7200.
constexpr std::size_t encoded_bytes = chunk_frames + chunk_frames / 4 + 7200;

void quiet(const char*, va_list) {}

float clipped(float x) { return std::isnan(x) ? 0.0f : std::clamp(x, -1.0f, 1.0f); }

// A text frame in UTF-16 with the byte order mark LAME asks for.
bool set_text(lame_t lame, const char* frame, const std::string& utf8)
{
    if (utf8.empty()) {
        return true;
    }
    const juce::String text = juce::String::fromUTF8(utf8.data(), static_cast<int>(utf8.size()));
    std::vector<unsigned short> units{0xfeff};
    for (auto p = text.toUTF16().getAddress(); *p != 0; ++p) {
        units.push_back(static_cast<unsigned short>(*p));
    }
    units.push_back(0);
    return id3tag_set_textinfo_utf16(lame, frame, units.data()) == 0;
}

} // namespace

void Mp3Encoder::Close::operator()(lame_global_struct* g) const noexcept { lame_close(g); }

Mp3Encoder::Mp3Encoder() = default;
Mp3Encoder::~Mp3Encoder() = default;

bool Mp3Encoder::open(juce::OutputStream& out, double rate, const std::string& title, const std::string& album)
{
    lame_.reset(lame_init());
    if (lame_ == nullptr) {
        return false;
    }
    lame_t g = lame_.get();
    const int hz = static_cast<int>(std::lround(rate));
    lame_set_errorf(g, quiet);
    lame_set_debugf(g, quiet);
    lame_set_msgf(g, quiet);
    // The tag and the header are written here, not into LAME's bitstream.
    lame_set_write_id3tag_automatic(g, 0);
    bool ok = lame_set_num_channels(g, 2) == 0 && lame_set_in_samplerate(g, hz) == 0 &&
              lame_set_out_samplerate(g, hz) == 0 && lame_set_mode(g, JOINT_STEREO) == 0 &&
              lame_set_VBR(g, vbr_off) == 0 && lame_set_brate(g, mp3_kbps) == 0 && lame_set_quality(g, 2) == 0 &&
              lame_set_bWriteVbrTag(g, 1) == 0;
    id3tag_init(g);
    id3tag_v2_only(g);
    ok = ok && set_text(g, "TIT2", title) && set_text(g, "TALB", album) && lame_init_params(g) == 0;
    // What it settled on: it may change a setting it can't do.
    if (!ok || lame_get_brate(g) != mp3_kbps || lame_get_out_samplerate(g) != hz) {
        return false;
    }

    out_ = &out;
    const std::size_t tag_bytes = lame_get_id3v2_tag(g, nullptr, 0);
    std::vector<unsigned char> tag(tag_bytes);
    if (tag_bytes > 0 &&
        (lame_get_id3v2_tag(g, tag.data(), tag.size()) != tag_bytes || !out.write(tag.data(), tag.size()))) {
        return false;
    }
    header_at_ = out.getPosition();
    left_.resize(chunk_frames);
    right_.resize(chunk_frames);
    encoded_.resize(encoded_bytes);
    return true;
}

bool Mp3Encoder::put(int bytes)
{
    return bytes >= 0 && (bytes == 0 || out_->write(encoded_.data(), static_cast<std::size_t>(bytes)));
}

bool Mp3Encoder::write(const float* left, const float* right, std::size_t frames)
{
    if (out_ == nullptr) {
        return false;
    }
    for (std::size_t at = 0; at < frames; at += chunk_frames) {
        const std::size_t n = std::min(chunk_frames, frames - at);
        std::transform(left + at, left + at + n, left_.begin(), clipped);
        std::transform(right + at, right + at + n, right_.begin(), clipped);
        if (!put(lame_encode_buffer_ieee_float(lame_.get(), left_.data(), right_.data(), static_cast<int>(n),
                                               encoded_.data(), static_cast<int>(encoded_.size())))) {
            return false;
        }
    }
    return true;
}

bool Mp3Encoder::finish()
{
    if (out_ == nullptr ||
        !put(lame_encode_flush(lame_.get(), encoded_.data(), static_cast<int>(encoded_.size())))) {
        return false;
    }
    const std::size_t bytes = lame_get_lametag_frame(lame_.get(), encoded_.data(), encoded_.size());
    const bool ok = bytes > 0 && bytes <= encoded_.size() && out_->setPosition(header_at_) &&
                    out_->write(encoded_.data(), bytes);
    out_ = nullptr;
    return ok;
}

} // namespace pun::platform
