// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/clip_text.hpp>

namespace pun::ui {

ClipWords clip_words(const engine::SamplerZone& zone, std::string_view clip_text)
{
    ClipWords out;
    for (const auto slot : {engine::SoundSlot::a, engine::SoundSlot::b}) {
        const auto* s = engine::speech_of(zone, slot);
        if (s != nullptr && (out.sound == nullptr || (engine::says_phrase(out.sound->settings().words) &&
                                                      s->settings().words == engine::SpeechWords::syllables))) {
            out.sound = s;
        }
    }
    if (out.sound != nullptr) {
        out.own = engine::speech_text_id(clip_text) != 0;
        out.text = out.own ? std::string(clip_text) : out.sound->settings().text;
    }
    return out;
}

SungPlaces sung_places(std::span<const engine::ClipNote> notes)
{
    const auto syllables = engine::note_syllables(notes);
    const std::size_t count = syllables.empty() ? 0 : std::size_t{syllables.back()} + 1;
    return {count, count < notes.size()};
}

std::vector<int> row_syllables(const engine::ClipContents& contents, std::uint8_t pitch, std::uint32_t first_step,
                               std::size_t cells, std::size_t syllables)
{
    std::vector<int> out(cells, -1);
    if (syllables == 0) {
        return out;
    }
    const std::uint64_t t = engine::ticks_per_step(contents.step);
    const std::uint64_t from = first_step * t;
    const auto of_note = engine::note_syllables(contents.notes);
    // Of notes that start in one step the cell shows the first; a start wins
    // over a note that goes on into the step.
    std::vector<bool> starts(cells, false);
    for (std::size_t i = 0; i < contents.notes.size(); ++i) {
        const auto& n = contents.notes[i];
        if (n.pitch != pitch || n.end() <= from || n.start >= from + cells * t) {
            continue;
        }
        const bool start = n.start >= from;
        const std::size_t cell = start ? static_cast<std::size_t>((n.start - from) / t) : 0;
        if (!starts[cell]) {
            out[cell] = static_cast<int>(of_note[i] % syllables);
            starts[cell] = start;
        }
    }
    return out;
}

ClipTextLine clip_text_line(const SpeechLineInput& in, const SungPlaces& places, bool locked)
{
    using Kind = SpeechLine::Kind;
    if (in.settings == nullptr) {
        return {};
    }
    if (locked) {
        return {{"REC PASS INTO THIS CLIP: ITS TEXT WAITS", Kind::hint}, "REC: WAITS"};
    }
    ClipTextLine out{speech_line(in), {}};
    if (needs_kana(in.settings->language, in.text, in.japanese_dictionary) && !reads_kanji(in.settings->voice)) {
        out.brief = "WRITE IN KANA";
    } else if (engine::speech_text_id(in.text) == 0) {
        out.brief = "NO WORDS YET";
    } else if (in.wait == SpeechWait::failed || in.wait == SpeechWait::cannot) {
        out.brief = "CAN'T BE MADE";
    } else if (in.wait != SpeechWait::none) {
        out.brief = "MAKING THEM";
    } else if (in.syllables == 0) {
        out.brief = "CAN'T BE SAID";
    } else if (in.settings->words == engine::SpeechWords::phrase_loop) { // issue #409
        out.line = {"PHRASE LOOP: EACH NOTE SAYS ALL THE WORDS, OVER AND OVER", Kind::info};
        out.brief = "ALL ON EACH NOTE";
    } else if (in.settings->words == engine::SpeechWords::phrase) {
        out.line = {"PHRASE: EACH NOTE SAYS ALL THE WORDS", Kind::info};
        out.brief = "ALL ON EACH NOTE";
    } else {
        const auto number = [](std::size_t n, const char* one, const char* many) {
            return std::to_string(n) + (n == 1 ? one : many);
        };
        const std::string counts = number(in.syllables, " SYLLABLE, ", " SYLLABLES, ");
        if (places.count == 0) {
            out.line = {counts + "NO NOTES YET", Kind::info};
            out.brief = "NO NOTES YET";
            return out;
        }
        const std::string head = counts + (places.chords ? number(places.count, " NOTE OR CHORD: ", " NOTES AND CHORDS: ")
                                                         : number(places.count, " NOTE: ", " NOTES: "));
        if (in.syllables > places.count) {
            const std::size_t left = in.syllables - places.count;
            const std::string last = left == 1 ? "LAST ONE ISN'T" : "LAST " + std::to_string(left) + " AREN'T";
            out.line = {head + "THE " + last + " SUNG", Kind::hint};
            out.brief = last + " SUNG";
        } else if (in.syllables < places.count) {
            const std::string again = std::to_string(in.syllables + 1);
            out.line = {head + (places.chords ? "THEY START AGAIN AT NUMBER " : "THEY START AGAIN AT NOTE ") + again, Kind::hint};
            out.brief = "AGAIN FROM NOTE " + again;
        } else {
            out.line = {head + "ONE EACH", Kind::info};
            out.brief = "ONE EACH";
        }
    }
    return out;
}

} // namespace pun::ui
