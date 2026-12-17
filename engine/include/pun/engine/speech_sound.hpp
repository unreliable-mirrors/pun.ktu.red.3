// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// SPEECH, a sound that says words (issue #350, ADR 0374): what the voices
// read, and a sound's settings. The engine never makes speech and never sees
// the speech library: it is handed rendered audio with its syllable marks
// (SpeechAudio), as it is handed samples.
//
// A SpeechAudio is immutable, like a Sample: built off the audio thread,
// shared by std::shared_ptr through the ProjectSnapshot (a SpeechSound of the
// zone), read by the audio thread through raw pointers only. A voice keeps
// the snapshot it started under alive, and the speech with it.
//
// A clip has a TEXT, and the sound a default text. A sound holds one
// SpeechAudio per text it may need (its SpeechRenders), found on the audio
// thread by the text's id. A text with no render yet is silent;
// Engine::missing_speech() names those.

#include <pun/engine/sample.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pun::engine {

enum class SpeechWords : std::uint8_t {
    syllables, // each note sings the next syllable; held, its vowel goes on
    phrase,    // each note says the whole text
    // Issue #409 (ADR 0433): the whole text, and again from its start for as
    // long as the note is held (speech_voice.hpp); the key up releases it.
    phrase_loop,
};
// Each note says the whole text: PHRASE and PHRASE LOOP.
[[nodiscard]] constexpr bool says_phrase(SpeechWords w) noexcept
{
    return w != SpeechWords::syllables;
}

// How the notes sing (ADR 0374). Taken at each note on.
enum class SpeechMode : std::uint8_t {
    tune,  // issue #351: the voice pitched to the note, at its own speed, its formants kept
    robot, // issue #352: a vocoder: the words in the track's other sound, or in a saw at the note (vocoder.hpp)
    // Issue #420 (ADR 0433, 0436): the words made again by WORLD at the note,
    // the vowel stretched over it (speech_world.hpp). Until a render's
    // analysis has landed (SpeechRender::world), or past the WORLD voice
    // limit, a note sings as TUNE.
    world,
};
// TUNE's singing controls (CORRECT, the pitch movement, the voice colour,
// EARLY, BREATH) apply: TUNE and WORLD.
[[nodiscard]] constexpr bool sings(SpeechMode m) noexcept
{
    return m != SpeechMode::robot;
}

class SpeechWorld; // speech_world.hpp

// What a SPEECH sound is set to. Two sounds with the same voice, language and
// rate need the same renders.
struct SpeechSettings {
    static constexpr int min_words_per_minute = 80;
    static constexpr int max_words_per_minute = 450;
    static constexpr int default_words_per_minute = 175;
    static constexpr std::size_t max_text_bytes = 16384; // a text's, a clip's too
    static constexpr std::size_t max_name_bytes = 128;   // the voice's and the language's
    static constexpr const char* default_voice = "classic/silver"; // a new sound's: feminine (issue #362, ADR 0389)

    bool on = false; // off: the sound is not SPEECH
    SpeechWords words = SpeechWords::syllables;
    SpeechMode mode = SpeechMode::tune;
    std::string voice = default_voice; // names a voice for whoever renders; the engine only compares it
    std::string language = "en-us";
    int words_per_minute = default_words_per_minute;
    std::string text; // the sound's default: a clip without a TEXT, and live notes without a clip

    friend bool operator==(const SpeechSettings&, const SpeechSettings&) = default;
};

// Pulled into range (an unknown WORDS: SYLLABLES, MODE: TUNE; texts cut at a character).
void clamp_speech(SpeechSettings& s);

// A SPEECH sound's settings that sounding notes follow (issue #351): in the
// zone beside the sound (SamplerZone::speech_controls, SamplerSound's), not in
// SpeechSettings. Its OCT and cents are the zone's osc.oct and osc.cents.
struct SpeechControls {
    static constexpr double max_correct_ms = 1000.0;

    // CORRECT, TUNE: how fast the voice's own intonation is pulled onto the
    // note, the time constant in ms. 0: at once, flat on the note (hard
    // autotune); at the maximum never: the voice's own intonation, moved so
    // that its middle (its vowel's, PHRASE: the text's) is on the note.
    // A new sound: 40 ms, a soft pull (ADR 0433, issue #405); a set saved
    // without it reads 0 (platform's set_file).
    static constexpr double default_correct_ms = 40.0;
    double correct_ms = default_correct_ms;

    // ROBOT (issue #352). BANDS: into how many the speech's spectrum is
    // split; few sound coarser. SHIFT: the formants up or down, in semitones;
    // the pitch stays. BLEND: 0 the vocoder, 1 the voice as it is.
    static constexpr int min_bands = 8;
    static constexpr int max_bands = 32;
    static constexpr double max_shift = 12.0;
    int bands = 20;
    double shift = 0.0;
    double blend = 0.0;

    // Pitch movement, TUNE (issue #413, ADR 0433; speech_movement.hpp).
    // VIBRATO: its depth, +/- cents; VIB RATE: Hz; VIB DELAY: ms into a note
    // before it fades in (over vib_fade_ms); DRIFT: a slow wander, at most
    // +/- this many cents; SCOOP: ms over which each note slides in from the
    // previous note's pitch on the track. 0 amounts: not there (the sound of
    // before; a set saved without them reads 0). ROBOT doesn't use them.
    static constexpr double max_vibrato = 100.0;
    static constexpr double min_vib_rate = 3.0;
    static constexpr double max_vib_rate = 8.0;
    static constexpr double default_vib_rate = 5.5;
    static constexpr double max_vib_delay_ms = 1000.0;
    static constexpr double default_vib_delay_ms = 250.0;
    static constexpr double vib_fade_ms = 300.0;
    static constexpr double max_drift = 20.0;
    static constexpr double max_scoop_ms = 300.0;
    double vibrato = 0.0;
    double vib_rate = default_vib_rate;
    double vib_delay_ms = default_vib_delay_ms;
    double drift = 0.0;
    double scoop_ms = 0.0;

    // Voice colour, TUNE (issue #417, ADR 0433 decision 7; speech_colour.hpp).
    // BRIGHT: a singer's formant on the vowels, 0-1 (+6 dB round 3 kHz at 1);
    // BREATH: a breath before a phrase, 0-1. 0: not there (the sound of
    // before; a set saved without them reads 0). ROBOT doesn't use them.
    double bright = 0.0;
    double breath = 0.0;
    // EARLY (issue #416, ADR 0433 decision 6): a clip note's syllable starts
    // this much (0-1) of its onset consonant's spoken length (at most
    // max_early_seconds) before the note, so the vowel lands on it. 0: at the
    // note (the sound of before; a set saved without it reads 0). TUNE only.
    static constexpr double max_early_seconds = 0.200;
    double early = 0.0;

    friend bool operator==(const SpeechControls&, const SpeechControls&) = default;
};
void clamp_speech_controls(SpeechControls& c) noexcept;
// `text` cut to `max_bytes`, not inside a UTF-8 character.
void cut_text(std::string& text, std::size_t max_bytes);

// What to render: one text in one voice.
struct SpeechRequest {
    std::string voice;
    std::string language;
    int words_per_minute = SpeechSettings::default_words_per_minute;
    std::string text;

    friend bool operator==(const SpeechRequest&, const SpeechRequest&) = default;
};
[[nodiscard]] SpeechRequest speech_request(const SpeechSettings& s, std::string text);
[[nodiscard]] bool same_voice(const SpeechSettings& a, const SpeechSettings& b) noexcept;
[[nodiscard]] bool same_voice(const SpeechSettings& a, const SpeechRequest& b) noexcept;

// A text's identity for the audio thread: a 64-bit hash. 0: nothing to say
// (empty, or only white space), so a clip with such a TEXT uses the default.
[[nodiscard]] std::uint64_t speech_text_id(std::string_view text) noexcept;

// A syllable: positions are frames of the audio, end is one past the last;
// start <= vowel_start <= vowel_end <= end. In order.
struct SpeechSyllable {
    std::string text;       // its part of the spelling, for the editor ("" where there is none)
    std::uint32_t word = 0; // which word of the text it is in
    std::int64_t start = 0;
    std::int64_t end = 0;
    std::int64_t vowel_start = 0;
    std::int64_t vowel_end = 0;

    friend bool operator==(const SpeechSyllable&, const SpeechSyllable&) = default;
};

// Where a held syllable goes round: from `end` back to `start`, crossfaded
// over the `fade` frames before `end` (with those before `start`). Found in
// the part of the vowel that sounds (issue #364) when the SpeechAudio is made:
// two places that sound alike, whole periods apart, so the pitch holds.
// end == start: the vowel is too short.
struct SpeechHold {
    double start = 0.0;
    double end = 0.0;
    double fade = 0.0;

    [[nodiscard]] bool on() const noexcept { return end > start; }
    [[nodiscard]] double length() const noexcept { return end - start; }
};

// Held vowels move (issue #414, ADR 0433): in TUNE a held note reads its vowel
// slowly from `from` to the end of `hold`, so that the vowel's movement (a
// diphthong's glide) is spread over the note, then goes round `hold`. That is
// a short loop at the end of what sounds, where the vowel has arrived, or,
// where that one can't move, the syllable's own hold. Only where the voice
// has a steady pitch all the way: one voiced part, its marks' periods without
// a jump. Elsewhere on() is false and the note goes round the syllable's
// hold as before (the fallback).
struct SpeechMove {
    double from = 0.0;
    SpeechHold hold;

    [[nodiscard]] bool on() const noexcept { return hold.on() && from < hold.start - hold.fade; }
};

// The pitch of a speech (issue #351), for TUNE: found when the SpeechAudio is
// made, like the holds, so a set stores none of it. Immutable.
//
// A mark is one period of the voice, at the same place in each (by likeness to
// the one before, beginning at a loud one). A voiced part is a run of marks;
// outside them the speech has no pitch (silence, s, t).
class SpeechPitch {
public:
    struct Mark {
        std::int64_t at = 0;    // a frame of fine()
        float period = 0.0f;    // in frames of the audio
        float semitones = 0.0f; // the voice's own pitch, as a MIDI note
        float level = 0.0f;     // RMS of the period round it
    };
    struct Voiced {
        double from = 0.0; // in frames of the audio; the marks lie inside
        double to = 0.0;
        std::uint32_t first = 0;
        std::uint32_t count = 0; // at least 2
    };

    SpeechPitch() = default; // no pitch anywhere
    SpeechPitch(const Sample& audio, std::span<const SpeechSyllable> syllables);

    [[nodiscard]] bool empty() const noexcept { return voiced_.empty(); }
    [[nodiscard]] std::span<const Mark> marks() const noexcept { return marks_; }
    [[nodiscard]] std::span<const Voiced> voiced() const noexcept { return voiced_; } // in order, apart
    // The middle of the voice's own pitch, in a syllable's vowel; -1: of it all.
    [[nodiscard]] double middle(std::int32_t syllable) const noexcept
    {
        return syllable < 0 ? middle_ : middles_[static_cast<std::size_t>(syllable)];
    }
    // The audio at scale() times its rate (at least 40 kHz), so that a short
    // interpolation reads it well; readable in [-fine_guard, fine_frames() + fine_guard).
    static constexpr std::int64_t fine_guard = 4;
    [[nodiscard]] const float* fine() const noexcept { return fine_.data() + fine_guard; }
    [[nodiscard]] std::int64_t fine_frames() const noexcept { return fine_frames_; }
    [[nodiscard]] int scale() const noexcept { return scale_; }

private:
    std::vector<Mark> marks_;
    std::vector<Voiced> voiced_;
    std::vector<double> middles_; // one per syllable
    double middle_ = 60.0;
    std::vector<float> fine_;
    std::int64_t fine_frames_ = 0;
    int scale_ = 1;
};

// The shape of a speech's spectrum over time (issue #352), for ROBOT: found
// when the SpeechAudio is made, like the pitch. Immutable.
class SpeechBands {
public:
    static constexpr std::size_t count = 72;
    static constexpr double hop_seconds = 0.005;
    // The bands lie evenly on this scale (the ear's, in ERBs), 30 Hz to 12 kHz.
    [[nodiscard]] static double scale_of(double hz) noexcept { return 21.4 * std::log10(1.0 + hz / 229.0); }
    [[nodiscard]] static double hz_of(double scale) noexcept { return 229.0 * (std::pow(10.0, scale / 21.4) - 1.0); }
    static constexpr double lowest = 1.145;
    static constexpr double width = 0.4975;

    SpeechBands() = default; // silent
    SpeechBands(const Sample& audio, const SpeechPitch& pitch);

    // Adds to `power` (count of them) `gain` times each band's mean square at
    // the audio's frame `at`, and to `hiss` how much of it is one (s, t, f):
    // 0 to 1.
    void add(double at, float gain, float* power, float& hiss) const noexcept
    {
        if (rows_ == 0) {
            return;
        }
        const double row = std::clamp(at / hop_, 0.0, static_cast<double>(rows_ - 1));
        const auto i = std::min(static_cast<std::int64_t>(row), std::max<std::int64_t>(rows_ - 2, 0));
        const auto to_next = static_cast<float>(row - static_cast<double>(i));
        const float* a = values_.data() + static_cast<std::size_t>(i) * stride;
        const float* b = rows_ > 1 ? a + stride : a;
        const float ga = gain * (1.0f - to_next);
        const float gb = gain * to_next;
        for (std::size_t k = 0; k < count; ++k) {
            power[k] += a[k] * ga + b[k] * gb;
        }
        hiss += a[count] * ga + b[count] * gb;
    }

private:
    static constexpr std::size_t stride = count + 1; // the bands, the hiss
    std::vector<float> values_;
    std::int64_t rows_ = 0;
    double hop_ = 1.0; // in frames of the audio
};

class SpeechAudio {
public:
    // none: the audio isn't a voice with a pitch to find; TUNE plays it as it is.
    enum class Pitch : std::uint8_t { find, none };

    // `audio` mono (a stereo sample's left is read), not nullptr
    // (std::invalid_argument). Marks out of range or order are pulled in.
    // Finds each syllable's hold, the pitch and the bands: some milliseconds per second of speech.
    SpeechAudio(std::shared_ptr<const Sample> audio, std::vector<SpeechSyllable> syllables, Pitch pitch = Pitch::find);
    [[nodiscard]] static std::shared_ptr<const SpeechAudio> make(std::shared_ptr<const Sample> audio,
                                                                 std::vector<SpeechSyllable> syllables,
                                                                 Pitch pitch = Pitch::find);

    [[nodiscard]] const std::shared_ptr<const Sample>& audio() const noexcept { return audio_; }
    [[nodiscard]] const Sample& sample() const noexcept { return *audio_; }
    [[nodiscard]] std::span<const SpeechSyllable> syllables() const noexcept { return syllables_; }
    [[nodiscard]] const SpeechHold& hold(std::size_t syllable) const noexcept { return holds_[syllable]; }
    [[nodiscard]] const SpeechMove& move(std::size_t syllable) const noexcept { return moves_[syllable]; } // issue #414
    [[nodiscard]] const SpeechPitch& pitch() const noexcept { return pitch_; }
    [[nodiscard]] const SpeechBands& bands() const noexcept { return bands_; }
    // DIRECTION REV (issue #408, ADR 0433): the same speech backwards, made
    // with it: its audio (the left channel) reversed, each syllable mirrored,
    // in the reversed audio's order (this one's syllable i is the reversed
    // one's count - 1 - i), and its holds, pitch and bands found again in it.
    // A reversed syllable begins with its closing consonants, holds in its
    // vowel, and says its opening ones after the vowel, as a syllable does.
    // The reversed one's own reversed() is itself.
    [[nodiscard]] const SpeechAudio& reversed() const noexcept { return reversed_ != nullptr ? *reversed_ : *this; }

    // BREATH's measure (issue #417): the RMS of the syllables' vowels (none:
    // of the whole audio).
    [[nodiscard]] float vowel_level() const noexcept { return vowel_level_; }

private:
    struct Backwards {};
    SpeechAudio(Backwards, const SpeechAudio& forward, Pitch pitch);
    void find_marks(Pitch pitch); // the holds, the pitch, the bands

    std::shared_ptr<const SpeechAudio> reversed_; // nullptr in the reversed one
    float vowel_level_ = 0.0f;
    std::shared_ptr<const Sample> audio_;
    std::vector<SpeechSyllable> syllables_;
    std::vector<SpeechHold> holds_; // one per syllable
    std::vector<SpeechMove> moves_; // one per syllable
    SpeechPitch pitch_;
    SpeechBands bands_;
};

// The same marks and the same audio, by content.
[[nodiscard]] bool same_speech(const std::shared_ptr<const SpeechAudio>& a,
                               const std::shared_ptr<const SpeechAudio>& b) noexcept;

// A text and its speech, in the voice of the sound that holds it.
struct SpeechRender {
    std::string text;
    std::shared_ptr<const SpeechAudio> speech;
    // MODE WORLD (issue #420): the speech's WORLD analysis, made off the audio
    // thread once the sound is WORLD (Engine::analyse_world_next()); nullptr
    // until then, and in a sound that isn't WORLD (SpeechSound drops it). Not
    // saved: a set's renders are analysed again when it opens. Not compared.
    std::shared_ptr<const SpeechWorld> world;

    friend bool operator==(const SpeechRender& a, const SpeechRender& b) noexcept
    {
        return a.text == b.text && same_speech(a.speech, b.speech);
    }
};

// A zone's SPEECH sound (SamplerZone::speech), immutable like a Keymap.
class SpeechSound {
public:
    // nullptr when the settings are off. A render without speech, with
    // nothing to say, or of an earlier one's text is dropped.
    [[nodiscard]] static std::shared_ptr<const SpeechSound> make(SpeechSettings settings,
                                                                 std::vector<SpeechRender> renders = {});
    // `from` with other settings: its renders stay if the voice does.
    [[nodiscard]] static std::shared_ptr<const SpeechSound> with_settings(const std::shared_ptr<const SpeechSound>& from,
                                                                          SpeechSettings settings);

    [[nodiscard]] const SpeechSettings& settings() const noexcept { return settings_; }
    [[nodiscard]] std::span<const SpeechRender> renders() const noexcept { return renders_; } // by text
    [[nodiscard]] const SpeechRender* render_of(std::string_view text) const noexcept;
    // Audio thread: the speech of a text by its id (0: the default text);
    // nullptr: not rendered yet, or nothing to say.
    [[nodiscard]] const SpeechAudio* find(std::uint64_t text_id) const noexcept;
    // Audio thread (issue #420): its WORLD analysis, as find(); nullptr: none yet.
    [[nodiscard]] const SpeechWorld* find_world(std::uint64_t text_id) const noexcept;
    // WORLD: how many of its renders have no analysis yet.
    [[nodiscard]] std::size_t unanalysed() const noexcept;

private:
    SpeechSound(SpeechSettings settings, std::vector<SpeechRender> renders);

    struct Entry {
        std::uint64_t id = 0;
        const SpeechAudio* speech = nullptr;
        const SpeechWorld* world = nullptr;
    };
    [[nodiscard]] const Entry* entry(std::uint64_t text_id) const noexcept;
    SpeechSettings settings_;
    std::vector<SpeechRender> renders_;
    std::vector<Entry> index_; // by id
    Entry default_;
};

// What a note says (VoicePool::note_on): the clip's TEXT (its id; 0: the
// sound's default) and which of its syllables, counted on past the last (the
// voice wraps it).
struct SpeechNote {
    std::uint64_t text = 0;
    std::uint32_t syllable = 0;

    friend constexpr bool operator==(const SpeechNote&, const SpeechNote&) = default;
};

} // namespace pun::engine
