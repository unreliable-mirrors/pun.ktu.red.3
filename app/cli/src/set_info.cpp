// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/cli/set_info.hpp>

#include <pun/engine/clip.hpp>
#include <pun/engine/speech_sound.hpp>
#include <pun/engine/tempo_map.hpp>
#include <pun/ui/song_chain.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <utility>
#include <vector>

namespace pun::cli {

namespace {

// The length of a valid UTF-8 sequence at the start of `s`, 0 if it isn't one.
std::size_t utf8_sequence(std::string_view s)
{
    const auto b = [&](std::size_t i) { return static_cast<unsigned char>(s[i]); };
    const unsigned char c = b(0);
    std::size_t n = 0;
    std::uint32_t cp = 0;
    if (c < 0x80) {
        return 1;
    }
    if (c >= 0xC2 && c <= 0xDF) {
        n = 2;
        cp = c & 0x1Fu;
    } else if (c >= 0xE0 && c <= 0xEF) {
        n = 3;
        cp = c & 0x0Fu;
    } else if (c >= 0xF0 && c <= 0xF4) {
        n = 4;
        cp = c & 0x07u;
    } else {
        return 0;
    }
    if (s.size() < n) {
        return 0;
    }
    for (std::size_t i = 1; i < n; ++i) {
        if ((b(i) & 0xC0u) != 0x80u) {
            return 0;
        }
        cp = (cp << 6) | (b(i) & 0x3Fu);
    }
    const bool overlong = (n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000);
    const bool surrogate = cp >= 0xD800 && cp <= 0xDFFF;
    if (overlong || surrogate || cp > 0x10FFFF) {
        return 0;
    }
    return n;
}

void key(std::string& out, std::string_view name)
{
    append_json_string(out, name);
    out += ": ";
}

const char* boolean(bool b)
{
    return b ? "true" : "false";
}

std::string_view sound_kind(const engine::SetSound& s)
{
    if (s.osc.on()) {
        return "osc";
    }
    if (s.speech.on) {
        return "speech";
    }
    if (!s.keymap.empty()) {
        return "keymap";
    }
    if (s.audio != nullptr) {
        return "sample";
    }
    return "none";
}

std::string two_digits(std::size_t n)
{
    char buf[24];
    std::snprintf(buf, sizeof buf, "%02zu", n);
    return buf;
}

const engine::SetScene* scene_of(const engine::SetState& set, engine::SceneId id)
{
    for (const auto& s : set.scenes) {
        if (s.id == id) {
            return &s;
        }
    }
    return nullptr;
}

const engine::SetClip* clip_of(const engine::SetState& set, engine::ClipId id)
{
    if (id == engine::no_clip) {
        return nullptr;
    }
    for (const auto& c : set.clips) {
        if (c.id == id) {
            return &c;
        }
    }
    return nullptr;
}

// Engine::scene_length_beats over the set: its own, or AUTO's longest clip.
std::uint32_t scene_beats(const engine::SetState& set, const engine::SetScene& scene)
{
    if (!scene.contents.is_auto()) {
        return scene.contents.beats;
    }
    std::uint32_t beats = 0;
    for (const engine::ClipId id : scene.contents.slots) {
        if (const engine::SetClip* c = clip_of(set, id)) {
            beats = std::max(beats, c->contents.beats);
        }
    }
    return beats;
}

struct InfoTrack {
    std::size_t engine_track = 0;
    std::string name;
};

// The tracks as the row numbers them (apply_mute_solo's numbering).
std::vector<InfoTrack> info_tracks(const engine::SetState& set)
{
    std::vector<InfoTrack> out;
    if (set.row.present) {
        for (std::size_t p = 0; p < set.row.tracks.size(); ++p) {
            const auto& r = set.row.tracks[p];
            out.push_back({r.track, r.name.empty() ? "TRACK " + two_digits(p + 1) : r.name});
        }
        return out;
    }
    const std::size_t n = std::max<std::size_t>({1, set.tracks.size(), set.channels.size()});
    for (std::size_t t = 0; t < n; ++t) {
        out.push_back({t, "TRACK " + two_digits(t + 1)});
    }
    return out;
}

} // namespace

void append_json_string(std::string& out, std::string_view s)
{
    static constexpr char hex[] = "0123456789abcdef";
    out += '"';
    std::size_t i = 0;
    while (i < s.size()) {
        const char ch = s[i];
        const auto c = static_cast<unsigned char>(ch);
        if (c >= 0x80) {
            const std::size_t n = utf8_sequence(s.substr(i));
            if (n == 0) {
                out += "\xEF\xBF\xBD"; // U+FFFD
                ++i;
            } else {
                out.append(s.substr(i, n));
                i += n;
            }
            continue;
        }
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default:
            if (c < 0x20 || c == 0x7F) {
                out += "\\u00";
                out += hex[c >> 4];
                out += hex[c & 0xF];
            } else {
                out += ch;
            }
        }
        ++i;
    }
    out += '"';
}

std::string json_number(double v)
{
    if (!std::isfinite(v)) {
        return "null";
    }
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.3f", v);
    std::string s = buf;
    while (!s.empty() && s.back() == '0') {
        s.pop_back();
    }
    if (!s.empty() && s.back() == '.') {
        s.pop_back();
    }
    if (s == "-0") {
        s = "0";
    }
    return s;
}

std::string set_info_json(const engine::SetState& set, std::string_view file, double rate)
{
    const std::uint32_t meter = set.transport.beats_per_bar;
    std::string out = "{";
    key(out, "file");
    append_json_string(out, file);
    out += ", ";
    key(out, "version");
    out += "null, ";
    key(out, "tempo");
    out += json_number(set.transport.tempo_bpm) + ", ";
    key(out, "time_signature");
    append_json_string(out, std::to_string(set.transport.beats_per_bar) + "/" + std::to_string(set.transport.beat_unit));
    out += ", ";
    key(out, "rate");
    out += json_number(rate) + ", ";

    // The song: the chain once, as Engine::add_to_timeline counts it.
    engine::SongTimeline timeline(set.transport.tempo_bpm, rate > 0.0 ? rate : engine::SongTimeline::default_rate);
    std::uint64_t song_bars = 0;
    std::string chain;
    for (const engine::SetChainStep& step : set.chain.steps) {
        const engine::SetScene* scene = scene_of(set, step.scene);
        if (scene == nullptr) {
            continue;
        }
        const engine::SceneContents& c = scene->contents;
        if (c.has_tempo()) {
            timeline.tempo(c.tempo_bpm, static_cast<double>(c.ramp_bars) * static_cast<double>(meter));
        }
        const std::uint64_t bars = step.length == 0 ? engine::bars_holding(scene_beats(set, *scene), meter) : step.length;
        timeline.add_beats(bars * step.repeat * meter);
        song_bars += bars * step.repeat;
        chain += chain.empty() ? "{" : ", {";
        key(chain, "scene");
        chain += std::to_string(static_cast<std::size_t>(scene - set.scenes.data()) + 1) + ", ";
        key(chain, "bars");
        chain += std::to_string(bars) + ", ";
        key(chain, "repeat");
        chain += std::to_string(step.repeat) + "}";
    }
    const double seconds = song_bars > 0 ? timeline.seconds() : 0.0;
    key(out, "song");
    out += "{";
    key(out, "bars");
    out += std::to_string(song_bars) + ", ";
    key(out, "length");
    append_json_string(out, ui::clock_text(seconds));
    out += ", ";
    key(out, "seconds");
    out += json_number(seconds) + "}, ";

    // The tracks.
    const std::vector<InfoTrack> tracks = info_tracks(set);
    key(out, "tracks");
    out += "[";
    static const engine::SetTrack empty_track{};
    static const engine::SetChannel default_channel{};
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        const std::size_t t = tracks[i].engine_track;
        const engine::SetTrack& track = t < set.tracks.size() ? set.tracks[t] : empty_track;
        const engine::SetChannel& ch = t < set.channels.size() ? set.channels[t] : default_channel;
        out += i == 0 ? "{" : ", {";
        key(out, "number");
        out += std::to_string(i + 1) + ", ";
        key(out, "name");
        append_json_string(out, tracks[i].name);
        out += ", ";
        key(out, "a");
        append_json_string(out, sound_kind(track.a));
        out += ", ";
        key(out, "b");
        append_json_string(out, sound_kind(track.b));
        out += ", ";
        key(out, "muted");
        out += std::string(boolean(ch.mute)) + ", ";
        key(out, "soloed");
        out += std::string(boolean(ch.solo)) + "}";
    }
    out += "], ";

    // The scenes.
    key(out, "scenes");
    out += "[";
    for (std::size_t i = 0; i < set.scenes.size(); ++i) {
        const engine::SetScene& s = set.scenes[i];
        out += i == 0 ? "{" : ", {";
        key(out, "number");
        out += std::to_string(i + 1) + ", ";
        key(out, "name");
        append_json_string(out, s.contents.name);
        out += ", ";
        key(out, "bars");
        out += std::to_string(engine::bars_holding(scene_beats(set, s), meter)) + ", ";
        key(out, "tempo");
        out += (s.contents.has_tempo() ? json_number(s.contents.tempo_bpm) : std::string("null")) + "}";
    }
    out += "], ";

    key(out, "chain");
    out += "[" + chain + "], ";

    // SPEECH texts without a render (speech_warnings' rule), each once.
    key(out, "speech_unsung");
    out += "[";
    bool first = true;
    for (std::size_t t = 0; t < set.tracks.size(); ++t) {
        const engine::SetTrack& track = set.tracks[t];
        const std::array<std::pair<const engine::SetSound*, const char*>, 2> sounds{{{&track.a, "A"}, {&track.b, "B"}}};
        std::optional<std::size_t> number;
        for (std::size_t i = 0; i < tracks.size(); ++i) {
            if (tracks[i].engine_track == t) {
                number = i + 1;
                break;
            }
        }
        for (const auto& [sound, letter] : sounds) {
            if (!sound->speech.on) {
                continue;
            }
            std::vector<const std::string*> texts{&sound->speech.text};
            for (const engine::SetScene& scene : set.scenes) {
                const engine::ClipId id = t < scene.contents.slots.size() ? scene.contents.slots[t] : engine::no_clip;
                if (const engine::SetClip* c = clip_of(set, id)) {
                    texts.push_back(&c->contents.text);
                }
            }
            std::vector<std::string_view> listed;
            for (const std::string* text : texts) {
                if (engine::speech_text_id(*text) == 0 ||
                    std::find(listed.begin(), listed.end(), std::string_view(*text)) != listed.end() ||
                    std::any_of(sound->speech_renders.begin(), sound->speech_renders.end(),
                                [&](const engine::SpeechRender& r) { return r.text == *text; })) {
                    continue;
                }
                listed.emplace_back(*text);
                out += first ? "{" : ", {";
                first = false;
                key(out, "track");
                out += (number ? std::to_string(*number) : std::string("null")) + ", ";
                key(out, "sound");
                append_json_string(out, letter);
                out += ", ";
                key(out, "text");
                append_json_string(out, *text);
                out += "}";
            }
        }
    }
    out += "]}";
    return out;
}

} // namespace pun::cli
