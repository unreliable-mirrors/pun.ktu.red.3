// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "SpeechKit.h"

#if PUN_SPEECH_RENDER
 #include <pun/speech/render_set.hpp>
 #include <pun/speech/speech.hpp>
#endif

#include <string>
#include <utility>

namespace pun::app {

#if PUN_SPEECH_RENDER

SpeechKit speech_kit()
{
    const auto upper = [](std::string s) { // ASCII: an accent stays as it is
        for (char& c : s) {
            c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
        }
        return s;
    };
    SpeechKit kit;
    for (const auto& v : speech::voices()) {
        kit.voices.push_back({v.id, upper(v.name),
                              v.kind == speech::VoiceKind::feminine    ? "FEMININE"
                              : v.kind == speech::VoiceKind::masculine ? "MASCULINE"
                                                                       : "WHISPER"});
    }
    for (const auto& l : speech::languages()) {
        kit.languages.push_back({l.id, upper(l.name), upper(l.id)});
    }
    kit.render = [](const engine::SpeechRequest& request) {
        auto r = speech::render(request);
        return ui::SpeechWork::Result{std::move(r.speech), std::move(r.error)};
    };
    return kit;
}

#else

SpeechKit speech_kit()
{
    return {};
}

#endif

} // namespace pun::app
