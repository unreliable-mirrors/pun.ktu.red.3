// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// MODE WORLD (issue #420, ADR 0433 decision 17, ADR 0436): a SPEECH layer
// sung by a WORLD voice. See voice_pool.hpp and world_voices.hpp.
//
// As TUNE (render_tuned) for everything about the note: the pitch sung is the
// key + OCT and cents + the slide, x VARI x the pitch envelope, moved by
// VIBRATO, DRIFT and SCOOP, plus what CORRECT leaves of the voice's own
// intonation (WORLD's, from its middle); BRIGHT on the vowels; BLEND brings
// in the speech as it is said (the layer's SpeechReader, which goes on beside
// the WORLD place, as TUNE's plain read); FM moves the read, one period of
// the note sung. What differs is the sound: a WORLD voice at the place
// (WorldReader), its vowel stretched instead of going round a hold.

#include "world_voices.hpp"

#include <pun/engine/oscillator.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace pun::engine {

std::uint8_t VoicePool::take_world() noexcept
{
    WorldVoices& w = *world_;
    if (w.idle.empty()) { // the reserve busy too: none fades for nothing
        ++world_fallbacks_;
        return no_world;
    }
    if (world_used_ - world_fading_ >= world_voices) {
        // The oldest WORLD voice sounding fades out (as a stolen voice does)
        // on its own WORLD voice, a reserved one taking its place.
        Voice* oldest = nullptr;
        for (std::size_t i = 0; i < slots_; ++i) {
            for (Voice* layers : {slots_array_.get(), b_array_.get()}) {
                Voice& v = layers[i];
                if (v.world != no_world && !w.voices[v.world]->fading &&
                    (oldest == nullptr || v.start_time < oldest->start_time)) {
                    oldest = &v;
                }
            }
        }
        if (oldest != nullptr) {
            w.voices[oldest->world]->fading = true;
            ++world_fading_;
            ++world_steals_;
            if (!oldest->envelope.idle()) {
                oldest->envelope.fade(declick_frames_);
            }
        }
    }
    const std::uint8_t taken = w.idle.back();
    w.idle.pop_back();
    ++world_used_;
    return taken;
}

void VoicePool::free_world(Voice& v) noexcept
{
    if (v.world == no_world) {
        return;
    }
    WorldVoices::One& one = *world_->voices[v.world];
    if (one.fading) {
        one.fading = false;
        --world_fading_;
    }
    --world_used_;
    world_->idle.push_back(v.world);
    v.world = no_world;
}

const WorldReader* VoicePool::world_reader(const Voice& v) const noexcept
{
    return v.world != no_world ? &world_->voices[v.world]->reader : nullptr;
}

bool VoicePool::speech_leaving(const Voice& v) const noexcept
{
    const WorldReader* r = world_reader(v);
    return r != nullptr ? r->leaving() : v.speech.leaving();
}

bool VoicePool::speech_release(Voice& v) noexcept
{
    const bool plain = v.speech.release(); // BLEND's read
    if (v.world == no_world) {
        return plain;
    }
    return world_->voices[v.world]->reader.release();
}

// Makes the stream up to stream time `need` at least.
void VoicePool::WorldVoices::One::make_until(double need) noexcept
{
    constexpr auto n = static_cast<std::int64_t>(chunk);
    while (static_cast<double>(made) < need) {
        if (made - base + n > static_cast<std::int64_t>(size)) {
            // Keep what the reads may still reach: FM's and the resampler's.
            const auto keep =
                std::min(static_cast<std::int64_t>(std::floor(read - fm_reach)) - SincTable::half_taps - 4, made);
            const std::int64_t first = std::max(keep, base);
            std::memmove(out, out + (first - base), static_cast<std::size_t>(made - first) * sizeof(float));
            base = first;
        }
        const auto c = static_cast<std::size_t>(made / n);
        // The fades, and the held vowel's steady level (issue #433).
        gains[c % ring] = reader.gain() * reader.steady_gain(hz_to, static_cast<double>(n));
        double from = reader.frame();
        const bool wrapped = reader.advance(static_cast<double>(n));
        const double to = reader.frame();
        if (wrapped) {
            from = to; // PHRASE LOOP: from its start, not through it all
        }
        if (reader.done() && end < 0) {
            end = made + n;
        }
        float* o = out + (made - base);
        std::fill(o, o + n, 0.0f);
        voice.render(o, chunk, from, to, hz, hz_to);
        hz = hz_to;
        made += n;
    }
}

std::uint32_t VoicePool::render_world(Voice& v, float* left, float* right, std::uint32_t frames) noexcept
{
    using One = WorldVoices::One;
    One& w = *world_->voices[v.world];
    SpeechGrains& grains = grains_of(v);
    const float* fm = fm_mod_ != nullptr ? fm_mod_ + (v.frames_played - fm_base_[v.layer]) : nullptr;
    const double speech_rate = w.reader.world().rate();
    const double step = speech_rate / sample_rate_; // stream samples per frame
    constexpr double lead = One::chunk;
    for (std::uint32_t i = 0; i < frames; ++i) {
        // Counted from the note on, so it doesn't depend on the blocks.
        if (const std::int64_t played = v.frames_played + i; played % SpeechGrains::control_frames == 0) {
            const Zone& z = zones_[v.zone];
            const double note = 60.0 + v.shift + glide_offset(v, played) + z.osc_semitones[v.layer];
            const double moved =
                grains.movement.next(z.speech[v.layer], played, SpeechGrains::control_frames, sample_rate_);
            (void)w.reader.intonation(w.own); // as it was where the voice has none
            w.corrected += (w.own - w.corrected) * z.correct[v.layer];
            const double hz = osc_frequency(note + moved + w.own - w.corrected) * v.vari;
            w.hz_to = std::clamp(hz, SpeechReader::lowest_sung_hz, SpeechReader::highest_sung_hz);
            if (!(w.hz > 0.0)) {
                w.hz = w.hz_to;
            }
            grains.bright.aim(bright_eq_, z.speech[v.layer].bright, w.reader.vowel(), SpeechGrains::control_frames);
            v.fm_scale = speech_rate / (osc_frequency(note) * v.vari * 2.0 * std::numbers::pi);
            grains.blend(z.speech[v.layer].blend, sample_rate_);
        }
        const double heard = w.read - lead;
        const bool said = w.end >= 0 && heard >= static_cast<double>(w.end);
        const float env = said ? 0.0f : v.envelope.next();
        if (said || v.envelope.idle()) { // said, or released to 0: this frame is silent
            v.envelope.reset();
            v.frames_played += i;
            return i;
        }
        if (v.close_at >= 0 && v.frames_played + i >= v.close_at) { // issue #415
            w.reader.close();
            v.speech.close();
            v.close_at = -1;
        }
        const double offset =
            fm != nullptr ? std::clamp(static_cast<double>(fm[i]) * v.fm_scale, -One::fm_reach, One::fm_reach) : 0.0;
        const double at = w.read + offset;
        w.make_until(w.read + One::fm_reach + SincTable::half_taps + 2.0);
        float s = sinc_.read(w.out, at - static_cast<double>(w.base), step);
        // The fades, at the place heard.
        {
            const double c = std::floor(heard / lead);
            const auto k = static_cast<std::size_t>(c);
            const auto u = static_cast<float>(heard / lead - c);
            const float g0 = w.gains[k % One::ring];
            const float g1 = w.gains[(k + 1) % One::ring];
            s *= g0 + (g1 - g0) * u;
        }
        // BLEND (issue #422): the speech as it is said, at equal power. Its
        // reader goes on either way, unheard (ROBOT's pass()).
        float out = s;
        float wobble = grains.movement.gain();
        if (grains.blending()) {
            const float plain = v.speech.done() ? 0.0f : v.speech.next(sinc_, v.unit_rate);
            out = s * grains.sung_share() + plain * grains.plain_share();
            wobble = 1.0f + (wobble - 1.0f) * grains.sung_share();
            grains.next_blend();
        } else if (!v.speech.done()) {
            v.speech.pass(v.unit_rate);
        }
        const float y = grains.bright.run(bright_eq_, out) * (env * v.velocity * next_mix(v) * wobble);
        left[i] += y;
        right[i] += y;
        w.read += step;
    }
    v.frames_played += frames;
    return still_sounding;
}

} // namespace pun::engine
