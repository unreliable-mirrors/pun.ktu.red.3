// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// HELP (issue #366, ADR 0402, 0405): the top bar's `?` opens, in the
// browser, the manual (a PDF) at what is on screen. Plain code, unit tested
// without a window:
//
// - The topics: an id, which is the PDF's named destination
//   (https://dl.ktu.red/pun.ktu.red.3-<version>-manual.pdf#nameddest=<id>).
//   Anything without a topic opens the PDF at its start (no fragment).
// - What is on screen (HelpSituation) to its topic, topmost first: a panel
//   over everything (LICENCE, MAPPINGS, SETTINGS), then EXPORT, HUM, the
//   keymap editor and the sound pickers, then the part of the frame touched
//   last: the SOUND block (SOUND IN, SHAPE or SPEECH), the view's own area
//   (the TRACKS row in INSTRUMENT, the grid in SCENES) or the bottom row,
//   whose switcher tab shown is the topic (CONTEXT as RECENT SOUNDS, CLIP
//   BAR or SONG CHAIN; TRACK FX; MODULATORS; MASTER).
// - The table as text, one id per line, as the repo keeps it in
//   assets/help-topics.txt for the site's PDF build to check.
//
// The button is the bar action `help` (bar_action::help, learnable).

#include <pun/ui/frame_layout.hpp>
#include <pun/ui/switcher.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace pun::ui {

inline constexpr std::string_view manual_url_prefix = "https://dl.ktu.red/pun.ktu.red.3-"; // + <version>-manual.pdf

enum class HelpTopic : std::uint8_t {
    contents, // no topic: the manual from its start
    recent_sounds,
    sound_in,
    keymap,
    shape,
    speech,
    hum,
    clip_bar,
    scenes,
    song_chain,
    track_fx,
    modulators,
    master,
    export_,
    settings,
    licence,
    instrument,
};

struct HelpTopicEntry {
    HelpTopic topic;
    std::string_view id; // "recent-sounds": the PDF's named destination
};

// Every topic but the contents, in the table's order.
[[nodiscard]] std::span<const HelpTopicEntry> help_topics() noexcept;
// The contents: id "contents" (no destination).
[[nodiscard]] std::string_view help_topic_id(HelpTopic topic) noexcept;
// The manual of app version `version` ("3.0.3") at the topic:
// https://dl.ktu.red/pun.ktu.red.3-3.0.3-manual.pdf#nameddest=track-fx;
// the contents without the fragment.
[[nodiscard]] std::string help_url(HelpTopic topic, std::string_view version);
// The bar's message after a tap on ?: "MANUAL: TRACK FX" (the id, dashes
// as spaces, upper case); "MANUAL: CONTENTS" without a topic. Also what
// --demo-help-tap shows (issue #387).
[[nodiscard]] std::string help_message(HelpTopic topic);
// "<id>\n" per topic, in the table's order (assets/help-topics.txt).
[[nodiscard]] std::string help_topics_text();

// The part of the frame pressed last (the top bar leaves it as it was).
enum class HelpArea : std::uint8_t {
    bottom, // the bottom row and the switcher (and a tab chosen by key or MIDI)
    sound,  // the SOUND block (INSTRUMENT)
    view,   // the rest of the view: the TRACKS and MIDI FX rows, the SCENES grid
};

struct HelpSituation {
    View view = View::instrument;
    Tab tab = Tab::context;   // the switcher's tab shown
    bool has_sound = false;   // the selected track has a sound
    bool load_into = false;   // LOAD INTO: CONTEXT is RECENT SOUNDS on a track with a sound
    bool sound_in = true;     // the SOUND block shows SOUND IN (else SHAPE)
    bool speech = false;      // SHAPE shows a SPEECH sound
    bool fullscreen = false;  // full-screen visuals
    HelpArea area = HelpArea::bottom;
    // Panels over it.
    bool licence = false;
    bool mappings = false;
    bool settings = false;
    bool export_panel = false;
    bool hum = false;
    bool keymap = false;
    bool sound_picker = false; // SOUNDS... or SAVE SOUND, over the SOUND block
};

[[nodiscard]] HelpTopic help_topic(const HelpSituation& situation) noexcept;

} // namespace pun::ui
