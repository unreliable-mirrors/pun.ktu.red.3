// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// MODE WORLD (issue #420, ADR 0433 decision 17, ADR 0436): the words made
// again by WORLD (M. Morise's vocoder, world/) at the note.
//
// SpeechWorld is a speech's analysis, made off the audio thread when its
// sound is WORLD (Engine::analyse_world_next()) and kept with the render
// (SpeechRender::world): DIO + StoneMask at 5 ms frames, at the speech's own
// rate, the syllables' vowels sung voiced; then each frame's minimum-phase
// spectra (pun::world::prepare()), which is all the voice reads. About
// 1.6 MB and 50-75 ms of work per second of speech. Immutable.
//
// WorldReader is a note's place in it (the place in time; VoicePool's WORLD
// voice makes the sound there, voice_pool_world.cpp):
//
//   SYLLABLES  from the syllable's start at the speech's own speed; the
//              vowel's sounding part (its 5 ms windows within 25 dB of its
//              loudest) is stretched over the note instead of going round a
//              hold: live, to where the vowel has arrived (its last window
//              within 6 dB of the loudest) over live_seconds, then held
//              there, a frame sung as long as the key is down; a clip note
//              whose length is known (spread_over()) all of it over the note.
//              The key up: through the rest of the vowel in jump_seconds,
//              then the closing consonants at their own speed; before the
//              vowel, or with nothing after it, the note's release ends it,
//              as TUNE's.
//              Issue #433: over the stretched vowel the level holds where
//              the vowel has arrived instead of following its spoken envelope
//              stretched: steady_gain() brings the voice's level at the place
//              (as sung, at the note's pitch: SpeechWorld::power()) to a
//              target, the spoken level at the speech's own pace until the
//              vowel has risen to its steady part (the onset keeps its
//              shape), then the level where it has arrived; within
//              steady_most_db, smoothed over steady_seconds. The key up takes
//              it back to the spoken level.
//   PHRASE    the whole speech once, at its own speed.
//   PHRASE LOOP  again from its start for as long as the note lasts: its end
//              fades out over 5 ms, its start in over 5 ms, nothing between.
//   REV        the same analysis read backwards (a speech's spectral
//              envelope has no direction): a syllable from its closing
//              consonants into its vowel, stretched as above towards its
//              start, the opening consonants after the key is up.
//
// Fades: a syllable cut out of the running speech begins over 2 ms, the
// speech ends over 5 ms. Everything goes by the place: the output doesn't
// depend on how a render is split.

#include <pun/engine/speech_sound.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace pun::world {
struct VoiceData;
} // namespace pun::world

namespace pun::engine {

class SpeechWorld {
public:
    static constexpr double frame_seconds = 0.005;
    // The voices' FFT: CheapTrick's for a 71 Hz floor at up to max_rate.
    static constexpr int fft_size = 1024;
    static constexpr double max_rate = 24000.0;
    static constexpr double sounding_db = 25.0; // the vowel's part that is stretched
    static constexpr double arrived_db = 6.0;   // where a live note's vowel holds

    // Not the audio thread. Never nullptr; usable() false where WORLD can't
    // sing it (no audio; a rate over max_rate): its notes sing as TUNE.
    [[nodiscard]] static std::shared_ptr<const SpeechWorld> analyse(const SpeechAudio& speech);

    [[nodiscard]] bool usable() const noexcept { return data_ != nullptr; }
    [[nodiscard]] const world::VoiceData& data() const noexcept { return *data_; }
    [[nodiscard]] double rate() const noexcept { return rate_; } // the speech's
    [[nodiscard]] double hop() const noexcept { return hop_; }   // frames of the speech per analysis frame
    // The voice's own pitch (as a MIDI note) at analysis frame `frame`
    // (fractional); false, `semitones` as it was: unvoiced there.
    bool intonation(double frame, double& semitones) const noexcept
    {
        if (semitones_.empty()) {
            return false;
        }
        const auto last = static_cast<double>(semitones_.size() - 1);
        const double at = std::clamp(frame, 0.0, last);
        const auto i = static_cast<std::size_t>(at);
        const std::size_t j = std::min(i + 1, semitones_.size() - 1);
        const float a = semitones_[i];
        const float b = semitones_[j];
        if (std::isnan(a) && std::isnan(b)) {
            return false;
        }
        const double u = at - static_cast<double>(i);
        semitones = std::isnan(a) ? static_cast<double>(b)
                    : std::isnan(b) ? static_cast<double>(a)
                                    : static_cast<double>(a) + (static_cast<double>(b) - static_cast<double>(a)) * u;
        return true;
    }
    // Issue #433: the power of the voice at analysis frame `frame`
    // (fractional) sung at `hz`: its periodic part at the harmonics of `hz`,
    // and its aperiodic part, as world::Voice makes them. Audio thread.
    [[nodiscard]] double power(double frame, double hz) const noexcept;
    // The middle of the voice's own pitch in a syllable's vowel; -1: of it all.
    [[nodiscard]] double middle(std::int32_t syllable) const noexcept
    {
        return syllable < 0 || static_cast<std::size_t>(syllable) >= middles_.size()
                   ? middle_
                   : middles_[static_cast<std::size_t>(syllable)];
    }
    // A syllable's vowel as stretched, in frames of the speech: its sounding
    // part [from, to), and its steady part's first and last window middles.
    struct Vowel {
        double from = 0.0;
        double to = 0.0;
        double steady_from = 0.0;
        double steady_to = 0.0;
        [[nodiscard]] bool on() const noexcept { return to > from; }
    };
    [[nodiscard]] const Vowel& vowel(std::size_t syllable) const noexcept { return vowels_[syllable]; }
    [[nodiscard]] std::size_t bytes() const noexcept;

private:
    SpeechWorld() = default;

    std::shared_ptr<const world::VoiceData> data_;
    std::vector<float> semitones_; // per analysis frame; NaN: unvoiced
    std::vector<float> noise_power_; // per analysis frame: its aperiodic part's (issue #433)
    std::vector<double> middles_;  // per syllable
    double middle_ = 60.0;
    std::vector<Vowel> vowels_; // per syllable
    double rate_ = 0.0;
    double hop_ = 1.0;
};

class WorldReader {
public:
    static constexpr double live_seconds = 0.8; // a live note's vowel, as TUNE's (SpeechReader)
    static constexpr double start_seconds = 0.002;
    static constexpr double end_seconds = 0.005;
    static constexpr double jump_seconds = 0.010; // the key up: the rest of the vowel
    static constexpr double tail_seconds = 0.010; // shorter: nothing is said after the vowel

    // Audio thread. False: nothing to say. As SpeechReader::start(), from
    // the forward speech and its analysis (usable()).
    bool start(const SpeechAudio& forward, const SpeechWorld& world, SpeechWords words, std::uint32_t syllable,
               bool reverse) noexcept;
    // A clip's note, whose length is known (issue #415's hook): the vowel's
    // sounding part spread over `seconds` (never said faster than spoken).
    // Before the note starts.
    void spread_over(double seconds) noexcept;
    // Closing consonants end with the note (issue #415, ADR 0448), as
    // SpeechReader::end_with(): a note `seconds` long from its start to its
    // key up. Right after start(). Returns when, in seconds from the start,
    // to close() so that the closing consonants (the 10 ms jump to the
    // vowel's end, then what follows it at its own speed) end with the note;
    // -1: nothing to close. Never before least_vowel_seconds into the vowel.
    // The vowel's sounding part is spread up to the close.
    static constexpr double least_vowel_seconds = 0.050;
    [[nodiscard]] double end_with(double seconds) noexcept;
    // Issue #415: the closing consonants now, the key still down (as release()).
    void close() noexcept { (void)release(); }
    // The key is up. True: the speech goes on to the syllable's end by itself.
    bool release() noexcept;
    // On by `frames` frames of the speech's own time. True if a PHRASE LOOP
    // went round to its start on the way.
    bool advance(double frames) noexcept;

    // The place now: in analysis frames, and in frames of the forward speech.
    [[nodiscard]] double frame() const noexcept { return place() / hop_; }
    [[nodiscard]] double place() const noexcept { return reversed_ ? to_ - u_ : from_ + u_; }
    // The fades now.
    [[nodiscard]] float gain() const noexcept;
    // Issue #433: the held vowel's steady level now, a gain on the voice sung
    // at `hz`; once per `frames` frames of the speech (it smooths). Audio
    // thread.
    static constexpr double steady_most_db = 24.0;
    static constexpr double steady_seconds = 0.020;
    static constexpr double unsteady_seconds = 0.005; // the key up: back to the spoken level
    [[nodiscard]] float steady_gain(double hz, double frames) noexcept;
    // The voice's own pitch, from its middle, in semitones; false: unvoiced
    // there. As TUNE's: through a vowel stretched over the note, read at the
    // speech's own pace to where the vowel has arrived, and held there
    // (slowed, it would wander round the note under a soft CORRECT).
    bool intonation(double& semitones) const noexcept
    {
        const double u = stretch_ && !leaving_ ? std::min(spoken_, stop_) : u_;
        double s = 0.0;
        if (!world_->intonation((reversed_ ? to_ - u : from_ + u) / hop_, s)) {
            return false;
        }
        semitones = std::clamp(s - world_->middle(said_), -24.0, 24.0);
        return true;
    }
    // BRIGHT (issue #417): how much of a vowel it is here, as SpeechReader::vowel().
    [[nodiscard]] float vowel() const noexcept;

    [[nodiscard]] bool done() const noexcept { return done_; }
    [[nodiscard]] bool holding() const noexcept { return stretch_ && !leaving_ && u_ >= ua_; }
    [[nodiscard]] bool leaving() const noexcept { return leaving_; }
    [[nodiscard]] bool frozen() const noexcept { return frozen_; }
    [[nodiscard]] bool loops() const noexcept { return loops_; }
    [[nodiscard]] bool reversed() const noexcept { return reversed_; }
    [[nodiscard]] std::int32_t syllable() const noexcept { return said_; }
    [[nodiscard]] const SpeechWorld& world() const noexcept { return *world_; }

private:
    // Issue #433: the voice's level at `u` (in the way it is read) sung at `hz`, dB.
    [[nodiscard]] double level_db(double u, double hz) const noexcept;

    const SpeechWorld* world_ = nullptr;
    std::span<const SpeechSyllable> syllables_;
    double rate_ = 1.0;
    double hop_ = 1.0;
    double from_ = 0.0; // what is said, in frames of the forward speech
    double to_ = 0.0;
    double length_ = 0.0;
    double u_ = 0.0; // how far into it, in the way it is read
    double spoken_ = 0.0; // how far at the speech's own pace (the intonation's place)
    // The vowel, in the way it is read: stretched over [ua_, stop_), held at
    // stop_, sounding to ub_.
    double ua_ = 0.0;
    double ub_ = 0.0;
    double stop_ = 0.0;
    double arrived_ = 0.0;
    double rise_ = 0.0;      // issue #433: where the vowel has risen to its steady part
    double steady_db_ = 0.0; // the level's move now, smoothed
    double target_db_ = 0.0; // the level where it has arrived, sung at target_hz_
    double target_hz_ = 0.0; // 0: not yet
    double pace_ = 1.0;
    double jump_pace_ = 1.0;
    double start_fade_ = 0.0; // 0: none (PHRASE)
    double end_fade_ = 1.0;
    double loop_fade_ = 1.0;
    std::int32_t said_ = -1;
    bool stretch_ = false;
    bool tail_ = false;
    bool leaving_ = false;
    bool frozen_ = false;
    bool loops_ = false;
    bool wrapped_ = false;
    bool reversed_ = false;
    bool done_ = false;
};

} // namespace pun::engine
