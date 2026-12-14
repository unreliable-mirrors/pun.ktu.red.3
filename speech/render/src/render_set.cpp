// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/speech/render_set.hpp>

#include <exception>
#include <utility>

namespace pun::speech {

std::shared_ptr<const engine::SpeechAudio> to_engine(const Speech& speech)
{
    if (speech.audio.empty()) {
        const float silence[1] = {0.0f};
        const double rate = speech.sample_rate > 0.0 ? speech.sample_rate : 22050.0;
        return engine::SpeechAudio::make(engine::Sample::make_mono(rate, silence), {});
    }
    std::vector<engine::SpeechSyllable> marks;
    marks.reserve(speech.syllables.size());
    for (const Syllable& s : speech.syllables) {
        engine::SpeechSyllable m;
        m.text = s.text;
        m.word = static_cast<std::uint32_t>(s.word);
        m.start = static_cast<std::int64_t>(s.start);
        m.end = static_cast<std::int64_t>(s.end);
        m.vowel_start = static_cast<std::int64_t>(s.vowel_start);
        m.vowel_end = static_cast<std::int64_t>(s.vowel_end);
        marks.push_back(std::move(m));
    }
    return engine::SpeechAudio::make(engine::Sample::make_mono(speech.sample_rate, speech.audio), std::move(marks));
}

Rendered render(const engine::SpeechRequest& request) noexcept
{
    Rendered out;
    try {
        out.request = request;
        if (request.voice != "classic") {
            out.error = "no voice \"" + request.voice + "\"";
            return out;
        }
        const Result r = speak({request.text, request.language, request.words_per_minute});
        if (!r.ok()) {
            out.error = r.message.empty() ? "speech failed" : r.message;
            return out;
        }
        out.speech = to_engine(r.speech);
    } catch (const std::exception&) {
        out.speech = nullptr; // out of memory
    }
    return out;
}

namespace {

template <class Target>
std::vector<Rendered> render_all(const std::vector<engine::SpeechRequest>& requests, Target add)
{
    std::vector<Rendered> failed;
    for (const engine::SpeechRequest& request : requests) {
        Rendered r = render(request);
        if (r.ok()) {
            add(r);
        } else {
            failed.push_back(std::move(r));
        }
    }
    return failed;
}

} // namespace

std::vector<Rendered> render_missing(engine::SetState& state)
{
    return render_all(engine::missing_speech(state),
                      [&](const Rendered& r) { (void)engine::add_speech(state, r.request, r.speech); });
}

std::vector<Rendered> render_missing(engine::Engine& engine)
{
    return render_all(engine.missing_speech(), [&](const Rendered& r) { (void)engine.add_speech(r.request, r.speech); });
}

} // namespace pun::speech
