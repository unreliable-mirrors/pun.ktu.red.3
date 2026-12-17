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
//              TUNE, a note of known length (a clip's, issue #415):
//              the consonants after the vowel start before the key up,
//              so that they end with the note (end_with(), close()).
//   PHRASE     the whole audio, once; the key up releases it.
//   PHRASE LOOP  (issue #409) the whole audio, and again for as long as the
//              note lasts: the phrase keeps its natural end (its own 5 ms
//              fade), crossfaded over 10 ms into its start, nothing added
//              between. The key up releases it as PHRASE; it goes on round
//              through the release.
//   REV        (DIRECTION, issue #408) any of them in the speech's reversed():
//              a syllable from its closing consonants into its vowel, the
//              vowel held as above, its opening consonants said backwards
//              after the key is up; PHRASE (LOOP) the text from its end. TUNE
//              sings the reversed voice's own pitch marks, CORRECT and the
//              pitch movement as forward; ROBOT vocodes the reversed speech.
// The speech ends with a ~5 ms fade, a syllable cut out of the running speech
// begins with a ~2 ms one, a jump is crossfaded, so nothing clicks.
// Everything goes by the position and by counted frames: the output doesn't
// depend on how a render is split.
//
// Time and pitch. next() reads the speech at `step` frames of speech per
// frame. ROBOT (issue #352, vocoder.hpp) uses it at the speech's own speed for
// what is said as it is, or only moves on (pass()); places() tells the
// vocoder where in the speech it is.
//
// TUNE (issue #351): next_tuned(). The same two heads, hold and fades are the
// place in time, at the speech's own speed. Where the speech has no pitch
// (SpeechPitch) it is next()'s plain read. In a voiced part, pitch-synchronous
// grains (PSOLA) take its place, over a 5 ms crossfade at the part's edges:
// one starts every period of the note, each a window round a pulse of the
// voice, read at the speech's own speed, so the pitch is the note's and the
// formants are the voice's. A grain is a mix of the two marks round its place,
// so the voice changes smoothly however many grains a period of it gives.
//
//   a grain's half-length  the note's period, at least 5 ms, at most the
//                          voice's own period (a second pulse in it would be
//                          heard) and 4 of the note's: at most 8 sound at once
//   its level              what makes the sum of the grains as loud as the voice
//                          was there, whichever part of it the note's harmonics
//                          fall on (up to 12 dB more); and a grain adds no DC
//
// Held vowels move (issue #414, ADR 0433): where the speech has a move for
// the syllable (SpeechMove), a held TUNE note doesn't go round its hold at
// once: the place goes slowly through the vowel to a short loop where it has
// arrived (spread_over()), then round that as before. The grains still read
// the voice at its own speed, a period at a time, so a mark sounds over and
// over as the place passes it: a pitch-synchronous stretch. The intonation
// keeps the speech's pace (sing()). The key up there goes to the vowel's
// end as from the hold. Where there is no move (its pitch not
// steady there), or the plain voice is heard at the note's start (BLEND), it
// goes round the hold as before; while any plain voice is heard, the place
// goes at the speech's own speed (the plain voice isn't read slowly).
//
// BLEND (issue #422, ADR 0434): the voiced part goes over from the grains to
// next()'s plain read of the same place, at equal power (ROBOT's law); what
// has no pitch is said as it is at every BLEND, as ROBOT's hisses. 100 % is
// next() frame for frame. One read of the speech gives both (read_both()).
//
// The grains (SpeechGrains) are kept beside the voice by whoever owns the
// reader. The cost has a bound: max_grains, each of at most 8 short reads.

#include <pun/engine/oscillator.hpp>
#include <pun/engine/resampler.hpp>
#include <pun/engine/speech_colour.hpp>
#include <pun/engine/speech_movement.hpp>
#include <pun/engine/speech_sound.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <span>

namespace pun::engine {

// One note's grains (TUNE, see above), its CORRECT, its pitch movement and BRIGHT.
class SpeechGrains {
public:
    static constexpr std::uint32_t control_frames = 16; // the pitch is worked out this often
    SpeechMovement movement; // issue #413: VIBRATO, DRIFT, SCOOP
    SpeechBright bright;     // issue #417: BRIGHT

    // BLEND (issue #422, ADR 0434), as ROBOT's: from the sung voice (0) to the
    // plain one (1), at equal power, gliding over 10 ms. Every control_frames
    // frames from the note's start; its shares move in straight lines between.
    // At the note's start it is at once where it is set.
    void blend(double to, double rate) noexcept
    {
        constexpr double there = 0.0005;
        if (!blend_started_ || std::abs(to - blend_) < there) {
            blend_ = to;
        } else {
            blend_ += (to - blend_) * (1.0 - std::exp(-static_cast<double>(control_frames) / (glide_seconds * rate)));
        }
        const double angle = blend_ * std::numbers::pi * 0.5;
        const float sung = blend_ >= 1.0 ? 0.0f : static_cast<float>(std::cos(angle));
        const float plain = blend_ >= 1.0 ? 1.0f : static_cast<float>(std::sin(angle));
        if (!blend_started_) {
            blend_started_ = true;
            sung_to_ = sung;
            plain_to_ = plain;
        }
        // From where the last ramp was going, so that a settled one is exact.
        sung_ = sung_to_;
        plain_ = plain_to_;
        constexpr float over = 1.0f / static_cast<float>(control_frames);
        sung_step_ = (sung - sung_) * over;
        plain_step_ = (plain - plain_) * over;
        sung_to_ = sung;
        plain_to_ = plain;
    }
    // Any of the plain voice heard until the next control: else the sung alone.
    [[nodiscard]] bool blending() const noexcept { return plain_ != 0.0f || plain_step_ != 0.0f; }
    [[nodiscard]] float sung_share() const noexcept { return sung_; } // now
    // MODE WORLD (issue #420), which mixes the two itself: the plain share
    // now, and on to the next frame's.
    [[nodiscard]] float plain_share() const noexcept { return plain_; }
    void next_blend() noexcept
    {
        sung_ += sung_step_;
        plain_ += plain_step_;
    }

private:
    friend class SpeechReader;
    static constexpr std::size_t max_grains = 20; // 8, and the longer ones of a lower pitch a moment ago
    static constexpr std::size_t max_reads = 8;   // two heads, either side of the hold's end, two marks
    struct Grain {
        double age = 0.0;    // frames since it began
        double middle = 0.0; // its half-length
        float over_middle = 0.0f;
        float dc = 0.0f;
        std::uint32_t reads = 0;
        std::int64_t at[max_reads] = {}; // marks
        float gain[max_reads] = {};
    };
    Grain grains_[max_grains];
    std::uint32_t count_ = 0;
    bool started_ = false;
    double phase_ = 0.0;     // of the note's period; a grain at 1
    double increment_ = 0.0; // its frequency / the engine's rate
    double own_ = 0.0;       // the voice's intonation now, semitones from its middle
    double corrected_ = 0.0; // how much of it CORRECT has taken off
    double levelled_ = -1.0; // frames since the level was worked out; < 0: never
    float level_ = 1.0f;
    float dc_ = 0.0f; // taken off every read, at level 1
    // BLEND: as it glides, and the shares of the voiced part, sung and plain.
    static constexpr double glide_seconds = 0.010;
    double blend_ = 0.0;
    bool blend_started_ = false;
    float sung_ = 1.0f;
    float sung_step_ = 0.0f;
    float sung_to_ = 1.0f;
    float plain_ = 0.0f;
    float plain_step_ = 0.0f;
    float plain_to_ = 0.0f;
};

class SpeechReader {
public:
    // Audio thread. False: nothing to say (no syllables; an empty one).
    // `syllable` wraps past the last. `rate`: the engine's sample rate.
    // `reverse` (DIRECTION REV, issue #408): the speech's reversed() read as
    // above, the same syllable in it: everything goes by that one.
    bool start(const SpeechAudio& forward, SpeechWords words, std::uint32_t syllable, double rate,
               bool reverse = false) noexcept
    {
        *this = SpeechReader{};
        const SpeechAudio& speech = reverse ? forward.reversed() : forward;
        reversed_ = reverse;
        const Sample& sample = speech.sample();
        pitch_ = &speech.pitch();
        syllables_ = speech.syllables(); // issue #417: BRIGHT's vowels
        bands_ = &speech.bands();
        audio_ = sample.channel(0);
        audio_rate_ = sample.sample_rate();
        edge_ = audio_rate_ * edge_seconds;
        frames_ = static_cast<double>(sample.frames());
        fade_frames_ = static_cast<std::uint32_t>(std::max(1.0, std::round(rate * jump_seconds)));
        end_ = frames_;
        loops_ = words == SpeechWords::phrase_loop;
        if (words == SpeechWords::syllables) {
            const std::size_t count = speech.syllables().size();
            if (count == 0) {
                return false;
            }
            said_ = static_cast<std::int32_t>(syllable % count);
            syllable_ = reverse ? static_cast<std::int32_t>(count) - 1 - said_ : said_;
            const SpeechSyllable& s = speech.syllables()[static_cast<std::size_t>(syllable_)];
            hold_ = speech.hold(static_cast<std::size_t>(syllable_));
            now_.position = static_cast<double>(s.start);
            now_.holds = hold_.on();
            vowel_start_ = static_cast<double>(s.vowel_start);
            vowel_end_ = static_cast<double>(s.vowel_end);
            end_ = static_cast<double>(s.end);
            start_ = now_.position;
            start_fade_ = std::min(sample.sample_rate() * start_seconds, (end_ - start_) / 4.0);
            tail_ = end_ - vowel_end_ >= sample.sample_rate() * tail_seconds;
            move_ = speech.move(static_cast<std::size_t>(syllable_)); // issue #414: TUNE takes it up
        }
        end_fade_ = std::max(std::min(sample.sample_rate() * end_seconds, (end_ - now_.position) / 4.0), 1.0);
        spoken_ = now_.position;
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
        if (!now_.went_round && now_.position < held_from()) {
            now_.holds = false;
            return false;
        }
        if (!tail_) {
            return false;
        }
        leave();
        return true;
    }

    // Closing consonants end with the note (issue #415, ADR 0433 decision 5).
    // A TUNE note whose length is known (a clip's, no MIDI FX): `frames`
    // frames from its start to its key up, read at `step` (the speech's own
    // speed) at `rate`. Right after start(). Returns when, in frames from the
    // start, the voice should close() so that its closing consonants (the
    // 10 ms jump to the vowel's end and what follows the vowel, at the
    // speech's own speed) end with the note; -1: nothing to close (PHRASE, a
    // syllable without a hold or without closing consonants). The vowel is
    // never cut shorter than least_vowel_seconds after its start: a note too
    // short for that and its consonants lets them run on past its end. A
    // vowel that moves (issue #414) spreads its movement up to the close.
    static constexpr double least_vowel_seconds = 0.050;
    [[nodiscard]] double end_with(double frames, double step, double rate) noexcept
    {
        if (syllable_ < 0 || !now_.holds || !(frames > 0.0) || !(step > 0.0)) {
            return -1.0;
        }
        const double closing =
            tail_ ? static_cast<double>(fade_frames_) + std::max(end_ - vowel_end_, 0.0) / step : 0.0;
        const double onset = std::max(vowel_start_ - start_, 0.0) / step;
        const double close_at = std::max(frames - closing, onset + least_vowel_seconds * rate);
        if (move_.on()) {
            // Moving at the speech's own speed at least (spread_over's clamp).
            const double to_move = std::max(move_.from - start_, 0.0) / step;
            spread_over(std::max(close_at - to_move, 1.0) / rate);
        }
        return tail_ ? close_at : -1.0;
    }
    // Issue #415: the closing consonants now, the key still down, as release()
    // goes from the hold, from anywhere in the vowel. Once only; nothing if
    // the note doesn't hold (it is said as it is) or has no consonants after.
    void close() noexcept
    {
        if (!leaving_ && now_.holds && tail_) {
            leave();
        }
    }

    // The next frame; `step` > 0 frames of speech per frame, the read moved
    // by `offset` (FM). Not once done().
    float next(const SincResampler& r, double step, double offset = 0.0) noexcept
    {
        return read_heads<false>(r, step, offset, step);
    }

    // ROBOT: a frame on without reading it.
    void pass(double step) noexcept
    {
        step_ = step;
        wrap(step);
        advance(now_, step);
        if (fade_left_ > 0) {
            advance(old_, step);
            --fade_left_;
        }
    }
    // ROBOT: where in the speech it will be `frames` frames on: up to
    // max_places places, their gains adding up to 1 (the beginning's and the
    // end's fades left out: fade()). Round a vowel's hold it comes to rest:
    // from the hold's start to its end it goes over to the mean of the hold,
    // and stays there, so that a long note doesn't waver with every round.
    struct Place {
        double at = 0.0;
        float gain = 0.0f;
    };
    static constexpr std::uint32_t rest_places = 8; // the hold, evenly
    static constexpr std::uint32_t max_places = 2 * (rest_places + 1);
    std::uint32_t places(std::uint32_t frames, double step, Place* out) const noexcept
    {
        std::uint32_t count = 0;
        const auto add = [&](const Head& h, float gain) noexcept {
            const double at = h.position + step * static_cast<double>(frames);
            if (h.holds) {
                const double into = h.went_round ? 1.0 : std::clamp((at - hold_.start) / hold_.length(), 0.0, 1.0);
                const auto rest = static_cast<float>(into);
                for (std::uint32_t i = 0; i < rest_places && rest > 0.0f; ++i) {
                    out[count++] = {hold_.start + hold_.length() * (i + 0.5) / rest_places, gain * rest / rest_places};
                }
                gain *= 1.0f - rest;
            }
            if (gain > 0.0f) {
                out[count++] = {std::min(at, end_), gain};
            }
        };
        float old = 0.0f;
        if (fade_left_ > frames) {
            const double t = static_cast<double>(fade_left_ - frames) / static_cast<double>(fade_frames_);
            old = static_cast<float>(t * t * (3.0 - 2.0 * t));
            add(old_, old);
        }
        add(now_, 1.0f - old);
        return count;
    }
    [[nodiscard]] const SpeechBands& bands() const noexcept { return *bands_; }
    // The syllable's own fades now, of what isn't read plain.
    [[nodiscard]] float fade() const noexcept
    {
        const double into = now_.position - start_;
        const double left = now_.holds ? end_fade_ : end_ - now_.position;
        float g = into < start_fade_ ? static_cast<float>(into / start_fade_) : 1.0f;
        if (left < end_fade_) {
            g *= static_cast<float>(std::max(left, 0.0) / end_fade_);
        }
        return g;
    }

    // TUNE. Every SpeechGrains::control_frames frames from the note's start,
    // before its frame: the pitch from here on. `note`: the note sung, with
    // everything that moves it, in semitones (as a MIDI note), `ratio`: times
    // this (VARI, the pitch envelope). `correct`: the part of the voice's
    // intonation still heard that CORRECT takes off now (1: all of it).
    void sing(SpeechGrains& g, double note, double ratio, double correct, double rate) const noexcept
    {
        // Going round the hold, the intonation stays where it was at its end:
        // the hold's own contour, over and over, would be a siren. Through a
        // vowel that moves (issue #414) it keeps the speech's own pace, as
        // before, to the hold's end, and stays there: slowed, it would wander
        // round the note under a soft CORRECT.
        if (!now_.went_round) {
            double own = g.own_;
            if (intonation(spoken_, own)) {
                g.own_ = std::clamp(own - pitch_->middle(syllable_), -24.0, 24.0);
            }
        }
        g.corrected_ += (g.own_ - g.corrected_) * correct;
        const double hz = osc_frequency(note + g.own_ - g.corrected_) * ratio;
        g.increment_ = std::clamp(hz, lowest_sung_hz, highest_sung_hz) / rate;
    }
    // TUNE: the next frame, as next() (`step`: the speech's own speed).
    float next_tuned(const SincResampler& r, SpeechGrains& g, double step, double offset = 0.0) noexcept
    {
        if (pitch_->empty()) {
            return next(r, step, offset);
        }
        // Issue #414: through a held vowel that moves, the place goes on
        // slowly; the grains still read the voice at its own speed. Taken
        // up at the note's start, unless the plain voice is heard then.
        if (!g.started_ && move_.on() && !g.blending() && spread_seconds_ > 0.0) {
            hold_ = move_.hold;
            move_from_ = move_.from;
            spread_over(spread_seconds_);
        }
        const double along = step * pace(g);
        slowed_ = slowed_ || along < step;
        if (!g.started_) {
            start_grains(g, step, along);
        }
        g.phase_ += g.increment_;
        if (g.phase_ >= 1.0) {
            g.phase_ -= 1.0;
            begin_grain(g, g.phase_ / g.increment_, step, along);
        }
        // Sung, they follow the syllable's own fades, as the plain read does.
        const float faded = fade();
        const float sung = read_grains(g, step * pitch_->scale(), offset * pitch_->scale()) * faded;
        if (!g.blending()) {
            const float out = sung + read_heads<true>(r, step, offset, along);
            follow_intonation(step);
            return out;
        }
        // BLEND (issue #422): what has no pitch is said as it is either way
        // (as ROBOT's hisses); the voiced part goes over from the grains to
        // the plain read, at the same place. The plain voice isn't read
        // slowly (issue #414): while any of it is heard, the place goes on at
        // the speech's own speed (pace()).
        const Reads heads = read_both(r, step, offset, along);
        const float out = sung * g.sung_ + heads.unsung + (heads.plain - heads.unsung) * g.plain_;
        g.sung_ += g.sung_step_;
        g.plain_ += g.plain_step_;
        follow_intonation(step);
        return out;
    }
    // Held vowels move (issue #414, ADR 0433). In TUNE, a held syllable whose
    // vowel can move (SpeechAudio::move()) reads it from the move's start to
    // the end of the move's hold at pace() of the speech's own speed, then
    // goes round that hold at the speech's own speed: the vowel's movement
    // spread over `seconds` (at the speech's own speed), at most most_stretch
    // times as long as it is said, never shorter. A live note doesn't know its length:
    // it is spread over live_seconds. A clip's note, whose length is known,
    // spreads it up to its closing consonants (end_with(), issue #415). 0,
    // before the note starts: it doesn't move.
    static constexpr double live_seconds = 0.8;
    static constexpr double most_stretch = 6.0;
    void spread_over(double seconds) noexcept
    {
        spread_seconds_ = seconds;
        if (move_from_ < 0.0) {
            return; // it doesn't move
        }
        const double spoken = (hold_.end - move_from_) / audio_rate_;
        pace_ = spoken / std::clamp(seconds, spoken, spoken * most_stretch);
    }
    // The place's speed through the moving vowel now, times the speech's own.
    [[nodiscard]] double pace(const SpeechGrains& g) const noexcept
    {
        if (move_from_ < 0.0 || !now_.holds || now_.went_round || leaving_ || fade_left_ > 0 || g.blending() ||
            now_.position < move_from_) {
            return 1.0;
        }
        return pace_;
    }
    // TUNE: the lowest and the highest pitch; a note beyond is sung at it.
    static constexpr double lowest_sung_hz = 20.0;
    static constexpr double highest_sung_hz = 4200.0;
    [[nodiscard]] bool done() const noexcept { return now_.position >= end_; }

    [[nodiscard]] double position() const noexcept { return now_.position; }
    // Where it is in the speech as given to start(): position(), mirrored back
    // when reversed (a voice's place, for the screen).
    [[nodiscard]] double shown_position() const noexcept
    {
        return reversed_ ? frames_ - 1.0 - now_.position : now_.position;
    }
    [[nodiscard]] bool reversed() const noexcept { return reversed_; }
    [[nodiscard]] bool loops() const noexcept { return loops_; } // PHRASE LOOP (issue #423: for the voice's info)
    // GLIDE (issue #411): frames of the speech from its start to where it is
    // first voiced, where a slide is heard: TUNE's pitch, or without one the
    // syllable's vowel. 0: voiced at once, or nowhere.
    [[nodiscard]] double unvoiced_lead() const noexcept
    {
        const auto voiced = pitch_ != nullptr ? pitch_->voiced() : std::span<const SpeechPitch::Voiced>{};
        if (voiced.empty()) {
            return syllable_ >= 0 ? std::clamp(vowel_start_ - start_, 0.0, end_ - start_) : 0.0;
        }
        // The first voiced part that ends after the start (in order, apart).
        const auto it = std::partition_point(voiced.begin(), voiced.end(),
                                             [this](const SpeechPitch::Voiced& v) noexcept { return v.to <= start_; });
        if (it == voiced.end() || it->from >= end_) {
            return 0.0;
        }
        return std::max(it->from - start_, 0.0);
    }
    // The syllable said, as the forward speech counts them; -1: the whole text.
    [[nodiscard]] std::int32_t syllable() const noexcept { return said_; }
    [[nodiscard]] bool holding() const noexcept { return now_.holds && (now_.went_round || now_.position >= held_from()); }
    [[nodiscard]] bool leaving() const noexcept { return leaving_; }
    // BRIGHT (issue #417, speech_colour.hpp): how much of a vowel the speech
    // is where it is now, 0 to 1: 0 outside the syllables' vowels, rising
    // over vowel_ramp_seconds from a vowel's start and falling over them to
    // its end; a vowel that holds has no end while it does. PHRASE: the
    // vowel of the syllable it is in.
    static constexpr double vowel_ramp_seconds = 0.020;
    [[nodiscard]] float vowel() const noexcept
    {
        if (syllables_.empty()) {
            return 0.0f;
        }
        const double at = now_.position;
        const SpeechSyllable* s = nullptr;
        if (syllable_ >= 0) {
            s = &syllables_[static_cast<std::size_t>(syllable_)];
        } else {
            const auto it = std::partition_point(syllables_.begin(), syllables_.end(), [at](const SpeechSyllable& x) {
                return static_cast<double>(x.start) <= at;
            });
            if (it == syllables_.begin()) {
                return 0.0f;
            }
            s = &*(it - 1);
        }
        const double ramp = std::max(audio_rate_ * vowel_ramp_seconds, 1.0);
        const double in = (at - static_cast<double>(s->vowel_start)) / ramp;
        const double out = now_.holds ? 1.0 : (static_cast<double>(s->vowel_end) - at) / ramp;
        return static_cast<float>(std::clamp(std::min(in, out), 0.0, 1.0));
    }

private:
    // From the vowel to its end over 10 ms, then what follows it, at the speech's own speed.
    void leave() noexcept
    {
        leaving_ = true;
        const double over = step_ * static_cast<double>(fade_frames_);
        const double to = std::max(vowel_end_ - over, now_.position);
        if (to > now_.position) {
            old_ = now_;
            fade_left_ = fade_frames_;
        }
        now_ = Head{to, false, false};
        spoken_ = to;
    }

    // Issue #414: where sing() reads the voice's intonation: the place, but
    // through a moving vowel at the speech's own pace, up to the hold's end.
    void follow_intonation(double step) noexcept
    {
        if (move_from_ >= 0.0 && now_.holds && !leaving_ && now_.position >= move_from_ && spoken_ >= move_from_) {
            spoken_ = std::min(spoken_ + step, hold_.end);
        } else {
            spoken_ = now_.position;
        }
    }
    [[nodiscard]] double held_from() const noexcept { return slowed_ ? std::min(move_from_, hold_.start) : hold_.start; }
    static constexpr double jump_seconds = 0.010; // from the held vowel to its end
    static constexpr double end_seconds = 0.005;
    static constexpr double start_seconds = 0.002;
    static constexpr double tail_seconds = 0.010; // shorter: nothing is said after the vowel

    struct Head {
        double position = 0.0;
        bool holds = false; // goes round the hold
        bool went_round = false;
    };

    // The two heads' plain reads. Unsung: only what the grains don't sing.
    template <bool Unsung>
    float read_heads(const SincResampler& r, double step, double offset, double along) noexcept
    {
        step_ = step;
        wrap(step);
        float s = value<Unsung>(r, now_, step, offset);
        advance(now_, along);
        if (fade_left_ > 0) {
            const float g = old_gain();
            s = s * (1.0f - g) + value<Unsung>(r, old_, step, offset) * g;
            advance(old_, along);
            --fade_left_;
        }
        return s;
    }
    // BLEND: both reads at once, from one read of the speech.
    struct Reads {
        float unsung = 0.0f;
        float plain = 0.0f;
    };
    Reads read_both(const SincResampler& r, double step, double offset, double along) noexcept
    {
        step_ = step;
        wrap(step);
        Reads s = value_both(r, now_, step, offset);
        advance(now_, along);
        if (fade_left_ > 0) {
            const float g = old_gain();
            const Reads o = value_both(r, old_, step, offset);
            s.unsung = s.unsung * (1.0f - g) + o.unsung * g;
            s.plain = s.plain * (1.0f - g) + o.plain * g;
            advance(old_, along);
            --fade_left_;
        }
        return s;
    }
    // As value(), both ways.
    Reads value_both(const SincResampler& r, const Head& h, double step, double offset) const noexcept
    {
        const auto read = [&](double at) noexcept {
            const float x = r.read(audio_, std::clamp(at + offset, 0.0, frames_), step);
            return Reads{(1.0f - voiced(at)) * x, x};
        };
        const auto scaled = [](Reads s, float g) noexcept { return Reads{s.unsung * g, s.plain * g}; };
        Reads s = read(h.position);
        if (const double into = h.position - start_; into < start_fade_) {
            s = scaled(s, static_cast<float>(into / start_fade_));
        }
        if (h.holds) {
            const double into = h.position - (hold_.end - hold_.fade);
            if (into <= 0.0) {
                return s;
            }
            const auto g = static_cast<float>(into / hold_.fade);
            const Reads o = read(h.position - hold_.length());
            return {s.unsung * (1.0f - g) + o.unsung * g, s.plain * (1.0f - g) + o.plain * g};
        }
        const double left = end_ - h.position;
        return left >= end_fade_ ? s : scaled(s, static_cast<float>(std::max(left, 0.0) / end_fade_));
    }
    [[nodiscard]] float old_gain() const noexcept
    {
        const double t = static_cast<double>(fade_left_) / static_cast<double>(fade_frames_);
        return static_cast<float>(t * t * (3.0 - 2.0 * t));
    }
    template <bool Unsung>
    float value(const SincResampler& r, const Head& h, double step, double offset) const noexcept
    {
        const auto read = [&](double at) noexcept {
            float plain = 1.0f;
            if constexpr (Unsung) {
                plain -= voiced(at);
                if (plain <= 0.0f) {
                    return 0.0f;
                }
            }
            return plain * r.read(audio_, std::clamp(at + offset, 0.0, frames_), step);
        };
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
    // PHRASE LOOP: the crossfade's length before the end, a new head at the
    // start; the old one says the end, with its own fade, as it fades out.
    // Not while another jump fades, nor for a phrase too short to hold two.
    void wrap(double step) noexcept
    {
        const double over = step * static_cast<double>(fade_frames_);
        if (!loops_ || fade_left_ > 0 || now_.position + over < end_ || end_ <= 2.0 * over) {
            return;
        }
        old_ = now_;
        fade_left_ = fade_frames_;
        now_ = Head{};
    }
    void advance(Head& h, double step) const noexcept
    {
        h.position += step;
        if (h.holds && h.position >= hold_.end) {
            h.position = hold_.start + std::fmod(h.position - hold_.end, hold_.length());
            h.went_round = true;
        }
    }

    // ---- TUNE ----
    static constexpr double edge_seconds = 0.005;       // of a voiced part, crossfaded
    static constexpr double level_seconds = 0.002;
    static constexpr double least_half_seconds = 0.005; // a grain's half-length, if the voice's period allows

    // The last voiced part that begins at or before `at`, or nullptr.
    [[nodiscard]] const SpeechPitch::Voiced* part_at(double at) const noexcept
    {
        if (at >= part_from_ && at < part_to_) {
            return part_;
        }
        const auto parts = pitch_->voiced();
        const auto next = std::upper_bound(parts.begin(), parts.end(), at,
                                           [](double p, const SpeechPitch::Voiced& v) { return p < v.from; });
        part_ = next == parts.begin() ? nullptr : &*(next - 1);
        part_from_ = part_ != nullptr ? part_->from : -1.0e300;
        part_to_ = next == parts.end() ? 1.0e300 : next->from;
        return part_;
    }
    // How much of the speech at `at` is sung: 0 to 1.
    [[nodiscard]] float voiced(double at) const noexcept
    {
        const SpeechPitch::Voiced* v = part_at(at);
        if (v == nullptr || at >= v->to) {
            return 0.0f;
        }
        const double edge = std::min(at - v->from, v->to - at) / edge_;
        return edge >= 1.0 ? 1.0f : static_cast<float>(edge * edge * (3.0 - 2.0 * edge));
    }
    // The mark at or before `at` (the part's first if none is) and the part
    // of the way to the next (0 at the part's last).
    [[nodiscard]] std::uint32_t mark_at(const SpeechPitch::Voiced& v, double at, double& way) const noexcept
    {
        const double fine = at * pitch_->scale();
        const SpeechPitch::Mark* first = pitch_->marks().data() + v.first;
        const SpeechPitch::Mark* last = first + v.count - 1;
        const SpeechPitch::Mark* next =
            std::upper_bound(first, last + 1, fine,
                             [](double p, const SpeechPitch::Mark& m) { return p < static_cast<double>(m.at); });
        const SpeechPitch::Mark* m = next == first ? first : next - 1;
        way = 0.0;
        if (next != first && m < last) {
            const auto from = static_cast<double>(m->at);
            way = (fine - from) / std::max(static_cast<double>((m + 1)->at) - from, 1.0);
        }
        return static_cast<std::uint32_t>(m - pitch_->marks().data());
    }
    // The voice's own pitch at `at`; false, `semitones` as it was: none there.
    bool intonation(double at, double& semitones) const noexcept
    {
        const SpeechPitch::Voiced* v = part_at(at);
        if (v == nullptr || at >= v->to) {
            return false;
        }
        double way = 0.0;
        const SpeechPitch::Mark* m = pitch_->marks().data() + mark_at(*v, at, way);
        semitones = static_cast<double>(m->semitones);
        if (way > 0.0) {
            semitones += (static_cast<double>((m + 1)->semitones) - semitones) * way;
        }
        return true;
    }

    void start_grains(SpeechGrains& g, double step, double along) noexcept
    {
        g.started_ = true;
        // As if the note had been sung before: the grains whose middle lies up
        // to a half-length either side of now.
        const double period = 1.0 / g.increment_;
        const double half = half_length(now_.position, period, step);
        const double before = std::floor(half / period);
        for (double k = -before; k * period < half; k += 1.0) {
            begin_grain(g, half - k * period, step, along);
        }
        // The next one's middle is the first whole period from there on.
        g.phase_ = 1.0 - g.increment_ - (std::ceil(half / period) - half / period);
    }
    // A grain's half-length in frames where the speech is at `at`.
    [[nodiscard]] double half_length(double at, double period, double step) const noexcept
    {
        double own = least_half_seconds * audio_rate_ / step;
        const double least = own;
        if (const SpeechPitch::Voiced* v = part_at(at); v != nullptr && at < v->to) {
            double way = 0.0;
            own = static_cast<double>(pitch_->marks()[mark_at(*v, at, way)].period) / step;
        }
        return std::max(std::min({std::max(period, least), own, 4.0 * period}), 2.0);
    }
    // The grain's level: the RMS of it repeated every `period` against the
    // voice's. And the DC it would add. Worked out every 2 ms at most, so its
    // cost has a bound; `step` in frames of SpeechPitch::fine().
    void set_level(SpeechGrains& g, const SpeechGrains::Grain& grain, double wanted, double period, double step) const noexcept
    {
        const float* x = pitch_->fine();
        const std::int64_t frames = pitch_->fine_frames();
        const auto window = [&](double from_middle) noexcept {
            const double u = from_middle / grain.middle;
            return std::max(1.0 - u * u, 0.0) * std::max(1.0 - u * u, 0.0);
        };
        const auto read = [&](double fine) noexcept { // nearest is enough
            const std::int64_t i = detail::floor_frame(fine + 0.5);
            double s = 0.0;
            for (std::uint32_t n = 0; n < grain.reads; ++n) {
                s += static_cast<double>(grain.gain[n] * x[std::clamp<std::int64_t>(grain.at[n] + i, -2, frames + 1)]);
            }
            return s;
        };
        double sum = 0.0;
        double windows = 0.0;
        const double half = grain.middle * step;
        for (double at = -half; at < half; at += pitch_->scale()) {
            const double w = window(at / step);
            sum += w * read(at);
            windows += w;
        }
        const double dc = sum / windows;
        constexpr int points = 32; // of one period
        double power = 0.0;
        for (int p = 0; p < points; ++p) {
            double s = 0.0;
            for (double at = -grain.middle + period * p / points; at < grain.middle; at += period) {
                s += window(at) * (read(at * step) - dc);
            }
            power += s * s;
        }
        const double rms = std::sqrt(power / points);
        const double level = std::clamp(wanted / std::max(rms, 1.0e-9), 0.25, 4.0);
        // Halfway each time: a change of the voice, not of the arithmetic.
        const auto by = g.levelled_ < 0.0 || g.count_ == 0 ? 1.0f : 0.5f;
        g.level_ += (static_cast<float>(level) - g.level_) * by;
        g.dc_ += (static_cast<float>(dc) - g.dc_) * by;
        g.levelled_ = 0.0;
    }
    // One that began `age` frames ago.
    void begin_grain(SpeechGrains& g, double age, double step, double along) noexcept
    {
        const double period = 1.0 / g.increment_;
        const double half = half_length(now_.position, period, step);
        SpeechGrains::Grain grain;
        grain.age = age;
        grain.middle = half;
        grain.over_middle = static_cast<float>(1.0 / half);
        const double ahead = (half - age) * along; // where the speech will be at its middle
        const float old = fade_left_ > 0 ? old_gain() : 0.0f;
        double wanted = 0.0;
        add_head(grain, now_, ahead, 1.0f - old, wanted);
        if (old > 0.0f) {
            add_head(grain, old_, ahead, old, wanted);
        }
        if (grain.reads == 0) {
            return; // nothing to sing here
        }
        if (g.levelled_ < 0.0 || (g.levelled_ += period) >= level_seconds * audio_rate_ / step) {
            set_level(g, grain, wanted, period, step * pitch_->scale());
        }
        grain.dc = g.dc_ * g.level_;
        for (std::uint32_t n = 0; n < grain.reads; ++n) {
            grain.gain[n] *= g.level_;
        }
        if (g.count_ == SpeechGrains::max_grains) { // the oldest makes room
            std::move(g.grains_ + 1, g.grains_ + g.count_, g.grains_);
            --g.count_;
        }
        g.grains_[g.count_++] = grain;
    }
    void add_head(SpeechGrains::Grain& grain, const Head& h, double ahead, float gain, double& wanted) const noexcept
    {
        double at = std::max(h.position + ahead, start_);
        if (h.holds) {
            if (at >= hold_.end) {
                at = hold_.start + std::fmod(at - hold_.end, hold_.length());
            }
            if (const double into = at - (hold_.end - hold_.fade); into > 0.0) {
                const auto over = static_cast<float>(into / hold_.fade);
                add_marks(grain, at - hold_.length(), gain * over, wanted);
                gain *= 1.0f - over;
            }
        } else if (at >= end_) {
            return;
        }
        add_marks(grain, at, gain, wanted);
    }
    // Adds the marks round `at`, and to `wanted` the level they have there.
    void add_marks(SpeechGrains::Grain& grain, double at, float gain, double& wanted) const noexcept
    {
        gain *= voiced(at);
        if (gain <= 0.0f) {
            return;
        }
        double way = 0.0;
        const std::uint32_t i = mark_at(*part_at(at), at, way);
        const SpeechPitch::Mark* m = pitch_->marks().data() + i;
        const auto add = [&](const SpeechPitch::Mark& mark, float amount) noexcept {
            if (amount > 0.0f && grain.reads < SpeechGrains::max_reads) {
                grain.at[grain.reads] = mark.at;
                grain.gain[grain.reads++] = amount;
                wanted += static_cast<double>(amount * mark.level);
            }
        };
        const auto to_next = static_cast<float>(way);
        add(*m, gain * (1.0f - to_next));
        if (way > 0.0) {
            add(*(m + 1), gain * to_next);
        }
    }
    // The sum of the grains now; `step` in frames of SpeechPitch::fine().
    float read_grains(SpeechGrains& g, double step, double offset) const noexcept
    {
        const float* x = pitch_->fine();
        const std::int64_t frames = pitch_->fine_frames();
        float out = 0.0f;
        std::uint32_t kept = 0;
        for (std::uint32_t k = 0; k < g.count_; ++k) {
            SpeechGrains::Grain& grain = g.grains_[k];
            const double from_middle = grain.age - grain.middle;
            if (from_middle >= grain.middle) {
                continue; // over
            }
            const float u = static_cast<float>(from_middle) * grain.over_middle;
            const float bell = 1.0f - u * u;
            const double at = from_middle * step + offset;
            const std::int64_t i = detail::floor_frame(at);
            // Cubic (Catmull-Rom), the same weights for every read.
            const auto f = static_cast<float>(at - static_cast<double>(i));
            const float w0 = f * (-0.5f + f * (1.0f - 0.5f * f));
            const float w1 = 1.0f + f * f * (-2.5f + 1.5f * f);
            const float w2 = f * (0.5f + f * (2.0f - 1.5f * f));
            const float w3 = f * f * (-0.5f + 0.5f * f);
            float s = 0.0f;
            for (std::uint32_t n = 0; n < grain.reads; ++n) {
                const float* p = x + std::clamp<std::int64_t>(grain.at[n] + i, -2, frames + 1);
                s += grain.gain[n] * (p[-1] * w0 + p[0] * w1 + p[1] * w2 + p[2] * w3);
            }
            out += (s - grain.dc) * bell * bell;
            grain.age += 1.0;
            if (kept != k) {
                g.grains_[kept] = grain;
            }
            ++kept;
        }
        g.count_ = kept;
        return out;
    }

    const float* audio_ = nullptr;
    const SpeechPitch* pitch_ = nullptr;
    const SpeechBands* bands_ = nullptr;
    std::span<const SpeechSyllable> syllables_; // issue #417
    // part_at()'s last answer, good in [part_from_, part_to_).
    mutable const SpeechPitch::Voiced* part_ = nullptr;
    mutable double part_from_ = 0.0;
    mutable double part_to_ = 0.0;
    double audio_rate_ = 0.0;
    double edge_ = 1.0;
    Head now_;
    Head old_; // fading out, fade_left_ frames more
    SpeechHold hold_;
    double frames_ = 0.0;
    double vowel_start_ = 0.0;
    double vowel_end_ = 0.0;
    double end_ = 0.0;
    double start_ = 0.0;
    double start_fade_ = 0.0; // 0: none (PHRASE)
    double end_fade_ = 1.0;
    double step_ = 1.0;
    std::uint32_t fade_frames_ = 1;
    std::uint32_t fade_left_ = 0;
    std::int32_t syllable_ = -1; // in the speech read (reversed: the reversed one's)
    std::int32_t said_ = -1;     // the same, as the forward speech counts
    bool reversed_ = false;      // issue #408: reading the speech's reversed()
    bool tail_ = false;
    bool leaving_ = false;
    bool loops_ = false; // PHRASE LOOP
    // Issue #414: where the held vowel moves from (< 0: it doesn't), the pace
    // through it, and whether it went slowly (the moving vowel then counts as
    // held: a key up there goes to the vowel's end, as from the hold).
    SpeechMove move_;
    double spread_seconds_ = live_seconds;
    double move_from_ = -1.0;
    double pace_ = 1.0;
    bool slowed_ = false;
    double spoken_ = 0.0; // where the intonation is read
};

} // namespace pun::engine
