// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The speech library and the engine, put together (issue #350, ADR 0374):
// what a set's SPEECH sounds still need rendering, rendered. Neither knows the
// other; this does, without JUCE, for the app and for offline programs. Its
// target, speech_render, exists where speech does (not on Android, ADR 0380):
// check `if(TARGET speech_render)` in CMake.
//
// Offline:
//   engine::SetState set = ...;              // SPEECH sounds, clips with TEXTs
//   speech::render_missing(set);             // now it plays, saves and exports
// The app: poll Engine::missing_speech() on the control thread, render() each
// on a worker thread, and hand it back with Engine::add_speech().

#include <pun/engine/engine.hpp>
#include <pun/engine/speech_sound.hpp>
#include <pun/speech/speech.hpp>

#include <memory>
#include <string>
#include <vector>

namespace pun::speech {

// The speech as the engine takes it. One with nothing to say (no audio) is a
// single silent frame without syllables, so its text counts as rendered.
[[nodiscard]] std::shared_ptr<const engine::SpeechAudio> to_engine(const Speech& speech);

struct Rendered {
    engine::SpeechRequest request;
    std::shared_ptr<const engine::SpeechAudio> speech; // nullptr: failed
    std::string error;                                 // English, for the log

    [[nodiscard]] bool ok() const noexcept { return speech != nullptr; }
};

// Any thread but the audio thread; milliseconds to seconds. The voices are
// speech::voices() and speech::neural_voices() (issue #348); another is an
// error with its name.
[[nodiscard]] Rendered render(const engine::SpeechRequest& request) noexcept;

// Renders everything missing, on this thread, and adds it. Returns what
// failed (those texts stay silent, and missing).
std::vector<Rendered> render_missing(engine::SetState& state);
// The control thread of an engine, when it may wait (tests, offline).
std::vector<Rendered> render_missing(engine::Engine& engine);

} // namespace pun::speech
