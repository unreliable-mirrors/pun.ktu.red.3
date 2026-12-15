// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/help_topics.hpp>

#include <array>

namespace pun::ui {

namespace {

// The manual PDF's named destinations (the site's PDF build checks each one
// listed in assets/help-topics.txt).
constexpr std::array<HelpTopicEntry, 16> topics{{
    {HelpTopic::recent_sounds, "recent-sounds"},
    {HelpTopic::sound_in, "sound-in"},
    {HelpTopic::keymap, "keymap"},
    {HelpTopic::shape, "shape"},
    {HelpTopic::speech, "speech"},
    {HelpTopic::hum, "hum"},
    {HelpTopic::clip_bar, "clip-bar"},
    {HelpTopic::scenes, "scenes"},
    {HelpTopic::song_chain, "song-chain"},
    {HelpTopic::track_fx, "track-fx"},
    {HelpTopic::modulators, "modulators"},
    {HelpTopic::master, "master"},
    {HelpTopic::export_, "export"},
    {HelpTopic::settings, "settings"},
    {HelpTopic::licence, "licence"},
    {HelpTopic::instrument, "instrument"},
}};

const HelpTopicEntry* find(HelpTopic topic) noexcept
{
    for (const auto& t : topics) {
        if (t.topic == topic) {
            return &t;
        }
    }
    return nullptr;
}

HelpTopic tab_topic(const HelpSituation& s) noexcept
{
    switch (s.tab) {
    case Tab::context:
        if (s.view == View::scenes) {
            return HelpTopic::song_chain;
        }
        return !s.has_sound || s.load_into ? HelpTopic::recent_sounds : HelpTopic::clip_bar;
    case Tab::track_fx: return HelpTopic::track_fx;
    case Tab::modulators: return HelpTopic::modulators;
    case Tab::master: return HelpTopic::master;
    }
    return HelpTopic::contents;
}

} // namespace

std::span<const HelpTopicEntry> help_topics() noexcept
{
    return topics;
}

std::string_view help_topic_id(HelpTopic topic) noexcept
{
    const auto* t = find(topic);
    return t != nullptr ? t->id : std::string_view("contents");
}

std::string help_url(HelpTopic topic, std::string_view version)
{
    std::string url = std::string(manual_url_prefix) + std::string(version) + "-manual.pdf";
    if (const auto* t = find(topic)) {
        url += "#nameddest=";
        url += t->id;
    }
    return url;
}

std::string help_message(HelpTopic topic)
{
    std::string out = "MANUAL: ";
    for (const char c : help_topic_id(topic)) {
        out += c == '-' ? ' ' : (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
    }
    return out;
}

std::string help_topics_text()
{
    std::string out;
    for (const auto& t : topics) {
        out += t.id;
        out += '\n';
    }
    return out;
}

HelpTopic help_topic(const HelpSituation& s) noexcept
{
    // Over everything, the frame included.
    if (s.licence) {
        return HelpTopic::licence;
    }
    if (s.mappings) {
        return HelpTopic::contents; // MIDI mapping has no topic yet
    }
    if (s.settings) {
        return HelpTopic::settings;
    }
    if (s.fullscreen) {
        return HelpTopic::contents; // only the visuals show
    }
    // Over a part of the frame.
    if (s.export_panel && s.view == View::scenes) {
        return HelpTopic::export_;
    }
    if (s.hum) {
        return HelpTopic::hum;
    }
    if (s.view == View::instrument) {
        if (s.keymap) {
            return HelpTopic::keymap;
        }
        if (s.sound_picker) {
            return HelpTopic::sound_in;
        }
    }
    // The part touched last.
    switch (s.area) {
    case HelpArea::sound:
        if (s.view == View::instrument) {
            return s.sound_in ? HelpTopic::sound_in : s.speech ? HelpTopic::speech : HelpTopic::shape;
        }
        return HelpTopic::scenes;
    case HelpArea::view: return s.view == View::instrument ? HelpTopic::instrument : HelpTopic::scenes;
    case HelpArea::bottom: break;
    }
    return tab_topic(s);
}

} // namespace pun::ui
