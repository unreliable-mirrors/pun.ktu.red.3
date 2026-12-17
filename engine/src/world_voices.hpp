// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// MODE WORLD (issue #420): the VoicePool's WORLD voices. Private to the
// engine's sources (voice_pool.cpp, voice_pool_world.cpp).
//
// A WORLD voice makes its note at the speech's own rate (22.05 kHz for most
// voices), a chunk of `chunk` samples at a time, into a short stream that the
// layer reads at the engine's rate with the pool's sinc resampler, as a
// sample is read. The WorldReader's place, the fades and the pitch go to the
// pun::world::Voice chunk by chunk; the stream is made ahead of what is heard
// by the voice's own lead (world::Voice::lead: what is heard at stream time t
// was made from the place at t - lead, so the read is that much later and
// the note is on time), FM's reach and the resampler's.

#include <pun/engine/speech_world.hpp>
#include <pun/engine/voice_pool.hpp>

#include <pun/world/world.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace pun::engine {

struct VoicePool::WorldVoices {
    struct One {
        static constexpr int chunk = world::Voice::lead;
        static constexpr std::size_t size = 512;  // the stream kept, in samples
        static constexpr std::size_t ring = 16;   // chunks' fades kept
        static constexpr double fm_reach = 64.0;  // FM moves the read at most this far, in samples

        One() : voice(SpeechWorld::fft_size) {}

        world::Voice voice;
        WorldReader reader;
        float out[size] = {};
        std::int64_t base = 0;  // stream time of out[0]
        std::int64_t made = 0;  // stream samples made, a whole number of chunks
        double read = 0.0;      // the stream time read now: heard time + lead
        std::int64_t end = -1;  // the stream time where the speech has been said; -1: not yet
        double hz = 0.0;        // the pitch at the end of the last chunk made; 0: none yet
        double hz_to = 0.0;     // the note's, at the last control
        double own = 0.0;       // the voice's intonation, semitones from its middle (CORRECT)
        double corrected = 0.0; // how much of it CORRECT has taken off
        float gains[ring] = {}; // the fades at each chunk's start, by chunk
        bool fading = false;    // fading out for a newer note (past world_voices)

        void make_until(double need) noexcept;
    };

    explicit WorldVoices(std::size_t count)
    {
        voices.reserve(count);
        idle.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            voices.push_back(std::make_unique<One>());
        }
        reset();
    }
    void reset() noexcept
    {
        idle.clear();
        for (std::size_t i = voices.size(); i-- > 0;) { // voice 0 is taken first
            voices[i]->fading = false;
            idle.push_back(static_cast<std::uint8_t>(i));
        }
    }

    std::vector<std::unique_ptr<One>> voices;
    std::vector<std::uint8_t> idle; // its capacity is every voice: never grows
};

} // namespace pun::engine
