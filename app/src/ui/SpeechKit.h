// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The speech library for the UI (issue #353): its voices, its languages and
// its render. All empty in a build without speech_render (Android, ADR 0380):
// a set's SPEECH sounds play there, new words can't be made.

#include <pun/platform/voice_pack.hpp>
#include <pun/ui/about_view.hpp>
#include <pun/ui/speech_panel.hpp>

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace pun::app {

struct SpeechKit {
    std::vector<ui::PickItem> voices;
    std::vector<ui::PickItem> languages; // by name
    ui::SpeechWork::Render render;
};

[[nodiscard]] SpeechKit speech_kit();
// Where the NEURAL voices and VOICES packs are: AppFolder::voices, or the
// folder set_voices_folder gave (--voices-folder, a test run's; issue #403).
// Set it at start, before the frame is made (it lists the voices then).
[[nodiscard]] std::filesystem::path voices_folder();
void set_voices_folder(std::filesystem::path folder);
// Issue #349: every voice, the NEURAL ones read again from the voices folder
// (after a VOICES pack is installed; any thread but the audio thread).
[[nodiscard]] std::vector<ui::PickItem> speech_voice_items();
// Issue #427 (ADR 0453): every language, by name: the built-in ones and
// those the installed VOICES packs bring (marked; ui::language_item), as the
// voices were last listed. Empty without speech_render.
[[nodiscard]] std::vector<ui::PickItem> speech_language_items();
// ABOUT...'s VOICES (issue #401, ADR 0421): each installed NEURAL voice with
// its licence, and from its pack its source and the credit it asks for. None
// without speech_render or the runtime. Any thread but the audio thread.
[[nodiscard]] std::vector<ui::VoiceCredit> neural_voice_credits();

// Issue #392 (ADR 0415): a NEURAL voice's item in the VOICE list: its name in
// capitals and, by its licence status (Voice::licence_status, from beside its
// model), a mark after it: none for FREE or CREDIT, "NC", "RES" (research
// only), "ARR" (all rights reserved; OCR-A has no copyright sign), "?"
// (UNKNOWN). No status (a voice copied in by hand): no mark.
// `unavailable` (Voice::unavailable): listed, not chosen ("NEEDS JAPANESE
// DICTIONARY", issue #396). `pitch` (Hz, its pack's `pitch`; issue #407): its
// range, HIGH, MID or LOW (ui::pitch_range); 0, none.
[[nodiscard]] ui::PickItem neural_voice_item(const std::string& id, const std::string& name,
                                             const std::string& language, const std::string& licence_status,
                                             const std::string& unavailable = {}, double pitch = 0.0);

// Issue #396: around a VOICES pack's install replacing its data folders, the
// speech library lets go of the Japanese dictionary and takes it again
// (Windows can't replace a folder whose files are open). Nothing without speech.
[[nodiscard]] platform::DataFolderUse speech_data_folder_use();
// Issue #426 (ADR 0451): a VOICES pack removed, the speech library lets go of
// a voice of `folder` kept in memory. Nothing without speech. Off the audio
// thread (GET VOICES' worker).
void speech_release_voices(const std::filesystem::path& folder);
// Issue #397 (ADR 0417): the voices folder has the Japanese dictionary (as
// the voices were last listed), so CLASSIC reads kanji too: kanji don't ask
// for kana (SpeechLineInput::japanese_dictionary). False without speech.
[[nodiscard]] bool japanese_dictionary_installed() noexcept;
[[nodiscard]] std::string_view licence_mark(std::string_view licence_status) noexcept;

} // namespace pun::app
