// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// One note's way through a SpeechAudio (issue #350, ADR 0374): which frame of
// the speech is said now. Part of a VoicePool voice (KeySource::speech).
//
//   SYLLABLES  from the syllable's start; with the key down, round the hold
//              in its vowel (SpeechHold), as long as the note lasts. The key
//              up before the vowel's hold: the note's release cuts the
//              syllable short. After it: the vowel stops and the consonants
//              after it are said ("ca-a-a-t"), at the note's level; with
//              none after it, the vowel goes on through the release.
//   PHRASE     the whole audio, once; the key up releases it.
// The speech ends with a ~5 ms fade, a syllable cut out of the running speech
// begins with a ~2 ms one, a jump is crossfaded, so nothing clicks.
// Everything goes by the position and by counted frames: the output doesn't
// depend on how a render is split.
//
// Time and pitch. next() reads the speech at `step` frames of speech per
// frame: pitch, formants and speed move together, as a tape's. TUNE (issue
// #351) plugs in here: keep the same two heads, the hold and the fades as the
// place in time, moved by `step` without the note's pitch, and take the sound
// at a head from pitch-synchronous grains at the note's pitch instead of
// value()'s plain read (pitch marks belong in SpeechAudio, made with the
// holds). ROBOT (issue #352) uses next() as it is, at the speech's own speed,
// as the vocoder's modulator (VoicePool::render_speech).

#include <pun/engine/resampler.hpp>
#include <pun/engine/speech_sound.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace pun::engine {

class SpeechReader {
public:
    // Audio thread. False: nothing to say (no syllables; an empty one).
    // `syllable` wraps past the last. `rate`: the engine's sample rate.
    bool start(const SpeechAudio& speech, SpeechWords words, std::uint32_t syllable, double rate) noexcept
    {
        *this = SpeechReader{};
        const Sample& sample = speech.sample();
        audio_ = sample.channel(0);
        frames_ = static_cast<double>(sample.frames());
        fade_frames_ = static_cast<std::uint32_t>(std::max(1.0, std::round(rate * jump_seconds)));
        end_ = frames_;
        if (words == SpeechWords::syllables) {
            const std::size_t count = speech.syllables().size();
            if (count == 0) {
                return false;
            }
            syllable_ = static_cast<std::int32_t>(syllable % count);
            const SpeechSyllable& s = speech.syllables()[static_cast<std::size_t>(syllable_)];
            hold_ = speech.hold(static_cast<std::size_t>(syllable_));
            now_.position = static_cast<double>(s.start);
            now_.holds = hold_.on();
            vowel_end_ = static_cast<double>(s.vowel_end);
            end_ = static_cast<double>(s.end);
            start_ = now_.position;
            start_fade_ = std::min(sample.sample_rate() * start_seconds, (end_ - start_) / 4.0);
            tail_ = end_ - vowel_end_ >= sample.sample_rate() * tail_seconds;
        }
        end_fade_ = std::max(std::min(sample.sample_rate() * end_seconds, (end_ - now_.position) / 4.0), 1.0);
        return end_ > now_.position;
    }

    // The key is up. True: the speech goes on to the syllable's end by itself
    // (the voice isn't released).
    bool release() noexcept
    {
        if (leaving_) {
            return true;
        }
        if (!now_.holds) {
            return false;
        }
        if (!now_.went_round && now_.position < hold_.start) {
            now_.holds = false;
            return false;
        }
        if (!tail_) {
            return false;
        }
        leaving_ = true;
        const double over = step_ * static_cast<double>(fade_frames_);
        const double to = std::max(vowel_end_ - over, now_.position);
        if (to > now_.position) {
            old_ = now_;
            fade_left_ = fade_frames_;
        }
        now_ = Head{to, false, false};
        return true;
    }

    // The next frame; `step` > 0 frames of speech per frame, the read moved
    // by `offset` (FM). Not once done().
    float next(const SincResampler& r, double step, double offset = 0.0) noexcept
    {
        step_ = step;
        float s = value(r, now_, step, offset);
        advance(now_, step);
        if (fade_left_ > 0) {
            const double t = static_cast<double>(fade_left_) / static_cast<double>(fade_frames_);
            const auto g = static_cast<float>(t * t * (3.0 - 2.0 * t));
            s = s * (1.0f - g) + value(r, old_, step, offset) * g;
            advance(old_, step);
            --fade_left_;
        }
        return s;
    }
    [[nodiscard]] bool done() const noexcept { return now_.position >= end_; }

    [[nodiscard]] double position() const noexcept { return now_.position; }
    [[nodiscard]] std::int32_t syllable() const noexcept { return syllable_; } // -1: the whole text
    [[nodiscard]] bool holding() const noexcept { return now_.holds && (now_.went_round || now_.position >= hold_.start); }
    [[nodiscard]] bool leaving() const noexcept { return leaving_; }

private:
    static constexpr double jump_seconds = 0.010; // from the held vowel to its end
    static constexpr double end_seconds = 0.005;
    static constexpr double start_seconds = 0.002;
    static constexpr double tail_seconds = 0.010; // shorter: nothing is said after the vowel

    struct Head {
        double position = 0.0;
        bool holds = false; // goes round the hold
        bool went_round = false;
    };

    float value(const SincResampler& r, const Head& h, double step, double offset) const noexcept
    {
        const auto read = [&](double at) noexcept { return r.read(audio_, std::clamp(at + offset, 0.0, frames_), step); };
        float s = read(h.position);
        if (const double into = h.position - start_; into < start_fade_) {
            s *= static_cast<float>(into / start_fade_);
        }
        if (h.holds) {
            const double into = h.position - (hold_.end - hold_.fade);
            if (into <= 0.0) {
                return s;
            }
            const auto g = static_cast<float>(into / hold_.fade);
            return s * (1.0f - g) + read(h.position - hold_.length()) * g;
        }
        const double left = end_ - h.position;
        return left >= end_fade_ ? s : s * static_cast<float>(std::max(left, 0.0) / end_fade_);
    }
    void advance(Head& h, double step) const noexcept
    {
        h.position += step;
        if (h.holds && h.position >= hold_.end) {
            h.position = hold_.start + std::fmod(h.position - hold_.end, hold_.length());
            h.went_round = true;
        }
    }

    const float* audio_ = nullptr;
    Head now_;
    Head old_; // fading out, fade_left_ frames more
    SpeechHold hold_;
    double frames_ = 0.0;
    double vowel_end_ = 0.0;
    double end_ = 0.0;
    double start_ = 0.0;
    double start_fade_ = 0.0; // 0: none (PHRASE)
    double end_fade_ = 1.0;
    double step_ = 1.0;
    std::uint32_t fade_frames_ = 1;
    std::uint32_t fade_left_ = 0;
    std::int32_t syllable_ = -1;
    bool tail_ = false;
    bool leaving_ = false;
};

} // namespace pun::engine
