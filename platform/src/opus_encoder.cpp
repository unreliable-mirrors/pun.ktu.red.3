// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "opus_encoder.hpp"

#include <pun/engine/version.hpp>

#include <opusenc.h>

#include <algorithm>
#include <cmath>

namespace pun::platform {

namespace {

constexpr std::size_t chunk_frames = 4800; // 100 ms
constexpr int channels = 2;
constexpr opus_int32 serial_number = 0x70756e33; // "pun3"

float clipped(float x) { return std::isnan(x) ? 0.0f : std::clamp(x, -1.0f, 1.0f); }

int write_page(void* user, const unsigned char* data, opus_int32 bytes)
{
    auto& sink = *static_cast<OpusFileEncoder::Sink*>(user);
    if (sink.out == nullptr || bytes < 0 || !sink.out->write(data, static_cast<std::size_t>(bytes))) {
        sink.failed = true;
        return 1;
    }
    return 0;
}

int close_stream(void*) { return 0; } // the stream is FinalFile's to close

struct Comments {
    OggOpusComments* c = ope_comments_create();
    ~Comments() { ope_comments_destroy(c); }
    Comments() = default;
    Comments(const Comments&) = delete;
    Comments& operator=(const Comments&) = delete;
    bool add(const char* tag, const std::string& value) const
    {
        return value.empty() || ope_comments_add(c, tag, value.c_str()) == OPE_OK;
    }
};

} // namespace

void OpusFileEncoder::Close::operator()(OggOpusEnc* e) const noexcept { ope_encoder_destroy(e); }

OpusFileEncoder::OpusFileEncoder() = default;
OpusFileEncoder::~OpusFileEncoder() = default;

bool OpusFileEncoder::open(juce::OutputStream& out, double rate, int kbps, const std::string& title,
                           const std::string& album)
{
    if (std::lround(rate) != 48000 || kbps <= 0) {
        return false;
    }
    const Comments comments;
    if (comments.c == nullptr || !comments.add("TITLE", title) || !comments.add("ALBUM", album) ||
        !comments.add("ENCODER", "pun.ktu.red.3 " + std::string(engine::version()))) {
        return false;
    }
    sink_ = Sink{&out, false};
    static const OpusEncCallbacks callbacks{write_page, close_stream};
    int error = OPE_OK;
    enc_.reset(ope_encoder_create_callbacks(&callbacks, &sink_, comments.c, 48000, channels, 0, &error));
    if (enc_ == nullptr || error != OPE_OK) {
        enc_.reset();
        return false;
    }
    OggOpusEnc* e = enc_.get();
    const opus_int32 bits = kbps * 1000;
    const bool set = ope_encoder_ctl(e, OPE_SET_SERIALNO(serial_number)) == OPE_OK &&
                     ope_encoder_ctl(e, OPUS_SET_BITRATE(bits)) == OPE_OK &&
                     ope_encoder_ctl(e, OPUS_SET_VBR(1)) == OPE_OK &&
                     ope_encoder_ctl(e, OPUS_SET_VBR_CONSTRAINT(0)) == OPE_OK &&
                     ope_encoder_ctl(e, OPUS_SET_COMPLEXITY(10)) == OPE_OK &&
                     ope_encoder_ctl(e, OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC)) == OPE_OK;
    // The headers now, through a write of no samples. libopusenc 0.2.1 sets
    // a stream's end only in a write, and takes the pre-skip as it writes
    // the headers: drained with no audio written, it would end the file at a
    // granule position never set, after too little padding.
    interleaved_.resize(chunk_frames * channels);
    if (!set || ope_encoder_write_float(e, interleaved_.data(), 0) != OPE_OK || sink_.failed) {
        enc_.reset();
        return false;
    }
    open_ = true;
    return true;
}

bool OpusFileEncoder::write(const float* left, const float* right, std::size_t frames)
{
    if (!open_) {
        return false;
    }
    for (std::size_t at = 0; at < frames; at += chunk_frames) {
        const std::size_t n = std::min(chunk_frames, frames - at);
        for (std::size_t i = 0; i < n; ++i) {
            interleaved_[2 * i] = clipped(left[at + i]);
            interleaved_[2 * i + 1] = clipped(right[at + i]);
        }
        if (ope_encoder_write_float(enc_.get(), interleaved_.data(), static_cast<int>(n)) != OPE_OK || sink_.failed) {
            return false;
        }
    }
    return true;
}

bool OpusFileEncoder::finish()
{
    if (!open_) {
        return false;
    }
    open_ = false;
    const bool ok = ope_encoder_drain(enc_.get()) == OPE_OK && !sink_.failed;
    enc_.reset();
    sink_.out = nullptr;
    return ok;
}

} // namespace pun::platform
