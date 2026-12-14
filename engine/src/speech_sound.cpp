// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/speech_sound.hpp>

#include <pun/engine/set_state.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace pun::engine {

void cut_text(std::string& text, std::size_t max_bytes)
{
    if (text.size() <= max_bytes) {
        return;
    }
    std::size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    text.resize(cut);
}

void clamp_speech(SpeechSettings& s)
{
    const SpeechSettings d;
    if (s.words != SpeechWords::syllables && s.words != SpeechWords::phrase) {
        s.words = d.words;
    }
    if (s.mode != SpeechMode::tune && s.mode != SpeechMode::robot) {
        s.mode = d.mode;
    }
    cut_text(s.voice, SpeechSettings::max_name_bytes);
    cut_text(s.language, SpeechSettings::max_name_bytes);
    if (s.voice.empty()) {
        s.voice = d.voice;
    }
    if (s.language.empty()) {
        s.language = d.language;
    }
    s.words_per_minute = std::clamp(s.words_per_minute, SpeechSettings::min_words_per_minute,
                                    SpeechSettings::max_words_per_minute);
    cut_text(s.text, SpeechSettings::max_text_bytes);
}

void clamp_speech_controls(SpeechControls& c) noexcept
{
    c.correct_ms = std::isfinite(c.correct_ms) ? std::clamp(c.correct_ms, 0.0, SpeechControls::max_correct_ms) : 0.0;
    c.bands = std::clamp(c.bands, SpeechControls::min_bands, SpeechControls::max_bands); // issue #352
    c.shift = std::isfinite(c.shift) ? std::clamp(c.shift, -SpeechControls::max_shift, SpeechControls::max_shift) : 0.0;
    c.blend = std::isfinite(c.blend) ? std::clamp(c.blend, 0.0, 1.0) : 0.0;
}

SpeechRequest speech_request(const SpeechSettings& s, std::string text)
{
    return {s.voice, s.language, s.words_per_minute, std::move(text)};
}

bool same_voice(const SpeechSettings& a, const SpeechSettings& b) noexcept
{
    return a.voice == b.voice && a.language == b.language && a.words_per_minute == b.words_per_minute;
}

bool same_voice(const SpeechSettings& a, const SpeechRequest& b) noexcept
{
    return a.voice == b.voice && a.language == b.language && a.words_per_minute == b.words_per_minute;
}

std::uint64_t speech_text_id(std::string_view text) noexcept
{
    if (text.find_first_not_of(" \t\r\n\v\f") == std::string_view::npos) {
        return 0;
    }
    std::uint64_t h = 14695981039346656037ull; // FNV-1a
    for (const char c : text) {
        h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    }
    return h != 0 ? h : 1;
}

namespace {

// How alike the `n` frames before a and before b are, -1 to 1, reading every
// `stride`-th.
double likeness(const float* x, std::int64_t a, std::int64_t b, std::int64_t n, std::int64_t stride) noexcept
{
    double ab = 0.0;
    double aa = 0.0;
    double bb = 0.0;
    for (std::int64_t i = 1; i <= n; i += stride) {
        const double p = static_cast<double>(x[a - i]);
        const double q = static_cast<double>(x[b - i]);
        ab += p * q;
        aa += p * p;
        bb += q * q;
    }
    const double e = std::sqrt(aa * bb);
    return e > 1e-12 ? ab / e : 0.0;
}

SpeechHold find_hold(const Sample& sample, const SpeechSyllable& s) noexcept
{
    const std::int64_t from = s.vowel_start;
    const std::int64_t length = s.vowel_end - s.vowel_start;
    constexpr std::int64_t shortest = 64;
    if (length < shortest) {
        return {};
    }
    const float* x = sample.channel(0);
    const double rate = sample.sample_rate();
    const auto ms = [rate](double m) { return static_cast<std::int64_t>(std::round(rate * m / 1000.0)); };
    const std::int64_t fade = std::max<std::int64_t>(std::min(ms(10.0), length / 6), 4);
    const std::int64_t window = std::max(fade, std::min(ms(12.0), length / 5));
    // The loop lies past the vowel's beginning (the consonant before still
    // colours it) and ends before the next one does.
    const std::int64_t first = from + std::max(window, length / 5);
    const std::int64_t longest = ms(350.0);
    const std::int64_t least = std::max<std::int64_t>(std::min(length / 4, ms(100.0)), 8);
    double best = -2.0;
    std::int64_t best_start = 0;
    std::int64_t best_end = 0;
    const auto score = [&](std::int64_t start, std::int64_t end, std::int64_t stride) {
        // A longer loop sounds less like a buzz.
        return likeness(x, start, end, window, stride) + 0.05 * static_cast<double>(end - start) / static_cast<double>(length);
    };
    const auto consider = [&](std::int64_t start, std::int64_t end, std::int64_t stride) {
        if (const double v = score(start, end, stride); v > best) {
            best = v;
            best_start = start;
            best_end = end;
        }
    };
    for (const int percent : {60, 65, 70, 75, 80, 85}) {
        const std::int64_t end = from + length * percent / 100;
        for (std::int64_t l = least; l <= longest && end - l >= first; l += 2) {
            consider(end - l, end, 3);
        }
    }
    if (best_end == 0) {
        return {};
    }
    const std::int64_t near = best_start;
    best = score(best_start, best_end, 1);
    for (std::int64_t start = std::max(near - 3, first); start <= near + 3; ++start) {
        consider(start, best_end, 1);
    }
    return {static_cast<double>(best_start), static_cast<double>(best_end), static_cast<double>(fade)};
}

} // namespace

SpeechAudio::SpeechAudio(std::shared_ptr<const Sample> audio, std::vector<SpeechSyllable> syllables, Pitch pitch)
    : audio_(std::move(audio)), syllables_(std::move(syllables))
{
    if (audio_ == nullptr) {
        throw std::invalid_argument("SpeechAudio: no audio");
    }
    std::int64_t at = 0;
    holds_.reserve(syllables_.size());
    for (SpeechSyllable& s : syllables_) {
        s.start = std::clamp(s.start, at, audio_->frames());
        s.end = std::clamp(s.end, s.start, audio_->frames());
        s.vowel_start = std::clamp(s.vowel_start, s.start, s.end);
        s.vowel_end = std::clamp(s.vowel_end, s.vowel_start, s.end);
        at = s.end;
        holds_.push_back(find_hold(*audio_, s));
    }
    if (pitch == Pitch::find) {
        pitch_ = SpeechPitch(*audio_, syllables_);
    }
    bands_ = SpeechBands(*audio_, pitch_);
}

std::shared_ptr<const SpeechAudio> SpeechAudio::make(std::shared_ptr<const Sample> audio,
                                                     std::vector<SpeechSyllable> syllables, Pitch pitch)
{
    return std::make_shared<const SpeechAudio>(std::move(audio), std::move(syllables), pitch);
}

bool same_speech(const std::shared_ptr<const SpeechAudio>& a, const std::shared_ptr<const SpeechAudio>& b) noexcept
{
    if (a == b) {
        return true;
    }
    return a != nullptr && b != nullptr && std::ranges::equal(a->syllables(), b->syllables()) &&
           same_audio(a->audio(), b->audio());
}

SpeechSound::SpeechSound(SpeechSettings settings, std::vector<SpeechRender> renders)
    : settings_(std::move(settings)), renders_(std::move(renders))
{
    std::erase_if(renders_, [](const SpeechRender& r) { return r.speech == nullptr || speech_text_id(r.text) == 0; });
    std::stable_sort(renders_.begin(), renders_.end(),
                     [](const SpeechRender& a, const SpeechRender& b) { return a.text < b.text; });
    renders_.erase(std::unique(renders_.begin(), renders_.end(),
                               [](const SpeechRender& a, const SpeechRender& b) { return a.text == b.text; }),
                   renders_.end());
    index_.reserve(renders_.size());
    for (const SpeechRender& r : renders_) {
        index_.push_back({speech_text_id(r.text), r.speech.get()});
    }
    std::sort(index_.begin(), index_.end(), [](const Entry& a, const Entry& b) { return a.id < b.id; });
    if (const SpeechRender* r = render_of(settings_.text); r != nullptr) {
        default_ = r->speech.get();
    }
}

std::shared_ptr<const SpeechSound> SpeechSound::make(SpeechSettings settings, std::vector<SpeechRender> renders)
{
    if (!settings.on) {
        return nullptr;
    }
    clamp_speech(settings);
    return std::shared_ptr<const SpeechSound>(new SpeechSound(std::move(settings), std::move(renders)));
}

std::shared_ptr<const SpeechSound> SpeechSound::with_settings(const std::shared_ptr<const SpeechSound>& from,
                                                              SpeechSettings settings)
{
    clamp_speech(settings);
    std::vector<SpeechRender> renders;
    if (from != nullptr && same_voice(from->settings_, settings)) {
        renders = from->renders_;
    }
    return make(std::move(settings), std::move(renders));
}

const SpeechRender* SpeechSound::render_of(std::string_view text) const noexcept
{
    const auto it = std::lower_bound(renders_.begin(), renders_.end(), text,
                                     [](const SpeechRender& r, std::string_view t) { return std::string_view(r.text) < t; });
    return it != renders_.end() && it->text == text ? &*it : nullptr;
}

const SpeechAudio* SpeechSound::find(std::uint64_t text_id) const noexcept
{
    if (text_id == 0) {
        return default_;
    }
    const auto it = std::lower_bound(index_.begin(), index_.end(), text_id,
                                     [](const Entry& e, std::uint64_t id) { return e.id < id; });
    return it != index_.end() && it->id == text_id ? it->speech : nullptr;
}

} // namespace pun::engine
