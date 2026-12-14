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
};

// What a SPEECH sound is set to. Two sounds with the same voice, language and
// rate need the same renders.
struct SpeechSettings {
    static constexpr int min_words_per_minute = 80;
    static constexpr int max_words_per_minute = 450;
    static constexpr int default_words_per_minute = 175;
    static constexpr std::size_t max_text_bytes = 16384; // a text's, a clip's too
    static constexpr std::size_t max_name_bytes = 128;   // the voice's and the language's

    bool on = false; // off: the sound is not SPEECH
    SpeechWords words = SpeechWords::syllables;
    std::string voice = "classic"; // names a voice for whoever renders; the engine only compares it
    std::string language = "en-us";
    int words_per_minute = default_words_per_minute;
    std::string text; // the sound's default: a clip without a TEXT, and live notes without a clip

    friend bool operator==(const SpeechSettings&, const SpeechSettings&) = default;
};

// Pulled into range (an unknown WORDS: SYLLABLES; texts cut at a character).
void clamp_speech(SpeechSettings& s);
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
// the vowel when the SpeechAudio is made: two places that sound alike, whole
// periods apart, so the pitch holds. end == start: the vowel is too short.
struct SpeechHold {
    double start = 0.0;
    double end = 0.0;
    double fade = 0.0;

    [[nodiscard]] bool on() const noexcept { return end > start; }
    [[nodiscard]] double length() const noexcept { return end - start; }
};

class SpeechAudio {
public:
    // `audio` mono (a stereo sample's left is read), not nullptr
    // (std::invalid_argument). Marks out of range or order are pulled in.
    // Finds each syllable's hold: some milliseconds for a long text.
    SpeechAudio(std::shared_ptr<const Sample> audio, std::vector<SpeechSyllable> syllables);
    [[nodiscard]] static std::shared_ptr<const SpeechAudio> make(std::shared_ptr<const Sample> audio,
                                                                 std::vector<SpeechSyllable> syllables);

    [[nodiscard]] const std::shared_ptr<const Sample>& audio() const noexcept { return audio_; }
    [[nodiscard]] const Sample& sample() const noexcept { return *audio_; }
    [[nodiscard]] std::span<const SpeechSyllable> syllables() const noexcept { return syllables_; }
    [[nodiscard]] const SpeechHold& hold(std::size_t syllable) const noexcept { return holds_[syllable]; }

private:
    std::shared_ptr<const Sample> audio_;
    std::vector<SpeechSyllable> syllables_;
    std::vector<SpeechHold> holds_; // one per syllable
};

// The same marks and the same audio, by content.
[[nodiscard]] bool same_speech(const std::shared_ptr<const SpeechAudio>& a,
                               const std::shared_ptr<const SpeechAudio>& b) noexcept;

// A text and its speech, in the voice of the sound that holds it.
struct SpeechRender {
    std::string text;
    std::shared_ptr<const SpeechAudio> speech;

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

private:
    SpeechSound(SpeechSettings settings, std::vector<SpeechRender> renders);

    struct Entry {
        std::uint64_t id = 0;
        const SpeechAudio* speech = nullptr;
    };
    SpeechSettings settings_;
    std::vector<SpeechRender> renders_;
    std::vector<Entry> index_; // by id
    const SpeechAudio* default_ = nullptr;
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
