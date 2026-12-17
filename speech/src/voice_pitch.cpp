// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/speech/voice_pitch.hpp>

#include <pun/speech/speech.hpp>
#include <pun/speech/world.hpp>

#include <algorithm>
#include <iterator>
#include <vector>

namespace pun::speech {

namespace {

double median_of(std::vector<double>& values)
{
    if (values.empty())
        return 0.0;
    const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
    std::ranges::nth_element(values, middle);
    if (values.size() % 2 != 0)
        return *middle;
    const double below = *std::max_element(values.begin(), middle);
    return (below + *middle) / 2.0;
}

} // namespace

std::string_view pitch_test_text(std::string_view language) noexcept
{
    const bool english = language.size() >= 2 && (language[0] == 'e' || language[0] == 'E')
                      && (language[1] == 'n' || language[1] == 'N') && (language.size() == 2 || language[2] == '-');
    return english ? "When the sunlight strikes raindrops in the air, they act as a prism and form a rainbow."
                   : "1, 2, 3, 4, 5, 6, 7, 8, 9, 10.";
}

double median_pitch(const float* audio, std::size_t frames, double sample_rate)
{
    world::AnalysisOptions options;
    options.pitch = world::PitchMethod::harvest; // fewer voicing errors than DIO
    std::vector<double> f0 = world::track_pitch(audio, frames, sample_rate, options);
    const std::size_t frames_in = f0.size();
    std::erase_if(f0, [](double f) { return f <= 0.0; });
    // At least a fifth of a second voiced, and a third of the frames: speech
    // is voiced in some 75-85 % of its frames; the whisper's breath, where
    // Harvest finds a pitch now and then, in under 20 %.
    const auto enough = std::max(static_cast<std::size_t>(200.0 / options.frame_period_ms), frames_in / 3);
    return f0.size() < enough ? 0.0 : median_of(f0);
}

double speaking_pitch(const std::string& voice, const std::string& language, int takes)
{
    Request request;
    request.language = language;
    request.voice = voice;
    // The language's text; when that gives none (piper-plus's Spanish, French
    // and Portuguese say nothing for digits), the English one, which any
    // reader of the Latin script says somehow.
    const std::string_view texts[] = {pitch_test_text(language), pitch_test_text("en")};
    for (std::size_t i = 0; i < std::size(texts); ++i) {
        if (i > 0 && texts[i] == texts[0])
            break; // English already
        request.text = std::string(texts[i]);
        std::vector<double> found;
        for (int take = 0; take < std::max(1, takes); ++take) {
            const Result r = speak(request);
            if (!r.ok())
                return 0.0; // the voice can't speak here
            const double hz = r.speech.audio.empty()
                                ? 0.0
                                : median_pitch(r.speech.audio.data(), r.speech.audio.size(), r.speech.sample_rate);
            if (hz <= 0.0)
                break;
            found.push_back(hz);
        }
        if (!found.empty())
            return median_of(found);
    }
    return 0.0;
}

} // namespace pun::speech
