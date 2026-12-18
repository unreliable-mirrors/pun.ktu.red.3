// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/speech_panel.hpp>

#include <pun/engine/speech_movement.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <exception>
#include <tuple>

namespace pun::ui {

namespace {

std::size_t slot_index(engine::SoundSlot slot) noexcept
{
    return slot == engine::SoundSlot::b ? 1 : 0;
}

std::string lower(std::string_view s)
{
    std::string out(s);
    for (char& c : out) {
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// The pitch line (issue #421)

double own_intonation(double seconds) noexcept
{
    return 70.0 * std::sin(3.1 * seconds + 0.6) + 25.0 * std::sin(7.3 * seconds);
}

PitchLine pitch_line_of(const engine::SpeechControls& controls, engine::SpeechMode mode)
{
    using namespace pitch_line;
    PitchLine out;
    engine::SpeechControls c = controls;
    engine::clamp_speech_controls(c);
    out.early = c.early;
    out.world = mode == engine::SpeechMode::world; // issue #420
    const auto n = static_cast<std::size_t>(std::lround(after_seconds / step_seconds)) + 1;
    out.cents.assign(n, 0.0f);
    if (mode == engine::SpeechMode::robot) {
        out.flat = true;
        return out;
    }
    // The engine's own movement (speech_movement.hpp), a fixed seed: the
    // same line every time. SCOOP from its first note's start.
    constexpr double rate = 1000.0;
    const auto frames = static_cast<std::uint32_t>(std::lround(step_seconds * rate));
    engine::SpeechMovement movement;
    movement.start(0x5eedu, c.scoop_ms > 0.0 ? engine::SpeechMovement::first_scoop : 0.0, c);
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) * step_seconds;
        // CORRECT: the own intonation pulled onto the note with its time
        // constant; OFF (the top of its range) leaves it; 0 ms flat at once.
        double pull = 0.0;
        if (c.correct_ms >= engine::SpeechControls::max_correct_ms) {
            pull = 1.0;
        } else if (c.correct_ms > 0.0) {
            pull = std::exp(-t * 1000.0 / c.correct_ms);
        }
        const double semitones =
            movement.next(c, static_cast<std::int64_t>(i) * static_cast<std::int64_t>(frames), frames, rate);
        out.cents[i] = static_cast<float>(own_intonation(t) * pull + semitones * 100.0);
    }
    return out;
}

Rect layout_pitch_line(const Rect& syllables, int used_bottom) noexcept
{
    using namespace pitch_line;
    if (syllables.empty()) {
        return {};
    }
    const int y = std::max(syllables.y, used_bottom + gap);
    const int h = std::min(max_h, syllables.bottom() - y);
    return h < min_h ? Rect{} : Rect{syllables.x, y, syllables.w, h};
}

std::pair<double, double> pitch_line_consonant(const PitchLine& line) noexcept
{
    const double start = -std::clamp(line.early, 0.0, 1.0) * pitch_line::consonant_seconds;
    return {start, start + pitch_line::consonant_seconds};
}

// ---------------------------------------------------------------------------
// The panel's layout

SpeechPanelLayout layout_speech_panel(const Rect& area, bool undo, bool keys)
{
    using namespace speech_panel;
    SpeechPanelLayout l;
    if (area.empty()) {
        return l;
    }
    int right = area.right();
    const auto key = [&](int w) {
        const Rect r{right - w, area.y, w, key_h};
        right = r.x - gap;
        return r;
    };
    if (keys) {
        if (undo) {
            l.undo = key(undo_w);
        }
        l.language = key(language_w);
        l.voice = key(voice_w);
    }
    l.text = {area.x, area.y, std::max(0, right - area.x), key_h};
    l.line = {area.x, area.bottom() - line_h, area.w, line_h};
    const int y = area.y + key_h + gap;
    l.syllables = {area.x, y, area.w, std::max(0, l.line.y - 2 - y)};
    return l;
}

// ---------------------------------------------------------------------------
// The syllables

SyllableRow layout_syllables(const Rect& area, std::span<const int> widths, std::span<const std::uint32_t> words,
                             std::size_t show)
{
    using namespace speech_panel;
    SyllableRow out;
    const std::size_t n = std::min(widths.size(), words.size());
    if (area.empty() || n == 0) {
        return out;
    }
    const int rows = std::max(1, (area.h + gap) / (syllable_h + gap));
    const int h = std::min(area.h, syllable_h);
    show = std::min(show, n - 1);
    std::vector<Rect> all(n);
    std::vector<int> page_of(n);
    int page = 0;
    int row = 0;
    int x = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const int w = std::clamp(widths[i], syllable_min_w, std::max(syllable_min_w, area.w));
        x += x > 0 && words[i] != words[i - 1] ? word_gap : 0;
        if (x > 0 && x + w > area.w) {
            x = 0;
            if (++row == rows) {
                row = 0;
                ++page;
            }
        }
        all[i] = {area.x + x, area.y + row * (h + gap), w, h};
        page_of[i] = page;
        x += w;
    }
    out.pages = page + 1;
    out.page = page_of[show];
    for (std::size_t i = 0; i < n; ++i) {
        if (page_of[i] == out.page) {
            if (out.boxes.empty()) {
                out.first = i;
            }
            out.boxes.push_back(all[i]);
        }
    }
    return out;
}

bool is_japanese(std::string_view language) noexcept
{
    return language == "ja" || language.starts_with("ja-");
}

namespace {

// A kana's place in the hiragana block (a katakana's one too); 0: not kana.
unsigned hiragana(unsigned code) noexcept
{
    if ((code >= 0x3041 && code <= 0x3096) || code == 0x3099 || code == 0x309a || code == 0x30fc) {
        return code;
    }
    return code >= 0x30a1 && code <= 0x30f6 ? code - 0x60 : 0;
}

constexpr unsigned kana_n = 0x3093;
constexpr unsigned kana_small_tsu = 0x3063;
constexpr unsigned kana_long = 0x30fc;

bool small_vowel(unsigned k) noexcept // ya, yu, yo, wa and the vowels
{
    return k == 0x3041 || k == 0x3043 || k == 0x3045 || k == 0x3047 || k == 0x3049 || k == 0x3083 || k == 0x3085 ||
           k == 0x3087 || k == 0x308e;
}

bool closes_with_n(unsigned next) noexcept // k g, t d n, m, r; 0: the word's end
{
    return next == 0 || (next >= 0x304b && next <= 0x3054) || (next >= 0x305f && next <= 0x306e) ||
           (next >= 0x307e && next <= 0x3082) || (next >= 0x3089 && next <= 0x308d);
}

// A label longer than speech_panel::label_width cut to its start and "…"
// (a quotation sung on one note, issue #412): a CJK character counts two.
void shorten_label(std::string& label)
{
    int width = 0;
    std::size_t keep = 0; // the bytes that fit with the "…"
    for (std::size_t i = 0; i < label.size();) {
        const auto lead = static_cast<unsigned char>(label[i]);
        const std::size_t size = lead < 0x80 ? 1 : lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
        const bool wide = lead >= 0xe3; // U+3000 and up: kana, kanji, Hangul, full-width forms
        width += wide ? 2 : 1;
        if (width <= speech_panel::label_width - 1) {
            keep = std::min(i + size, label.size());
        }
        i += size;
    }
    if (width > speech_panel::label_width) {
        label.resize(keep);
        while (!label.empty() && label.back() == ' ') {
            label.pop_back();
        }
        label += "\xe2\x80\xa6";
    }
}

} // namespace

std::vector<std::string> split_kana(std::string_view word, std::size_t count)
{
    struct Kana {
        unsigned code = 0;
        std::size_t at = 0; // its bytes: three from here
    };
    std::vector<Kana> kana;
    for (std::size_t i = 0; i < word.size(); i += 3) {
        const auto byte = [&](std::size_t k) { return i + k < word.size() ? static_cast<unsigned char>(word[i + k]) : 0u; };
        const unsigned code =
            byte(0) == 0xe3 ? hiragana(0x3000u | (byte(1) & 0x3fu) << 6 | (byte(2) & 0x3fu)) : 0u;
        if (code == 0) {
            return {};
        }
        kana.push_back({code, i});
    }
    if (kana.empty() || count == 0) {
        return {};
    }
    // Where syllables begin, in kana.
    std::vector<std::size_t> starts{0};
    for (std::size_t i = 1; i < kana.size(); ++i) {
        const unsigned k = kana[i].code;
        const bool first_of_it = i == 1 && kana[0].code == kana_small_tsu; // nothing said yet
        const bool joins = first_of_it || k == 0x3099 || k == 0x309a || k == kana_long || k == kana_small_tsu ||
                           small_vowel(k) || (k == kana_n && closes_with_n(i + 1 < kana.size() ? kana[i + 1].code : 0));
        if (!joins) {
            starts.push_back(i);
        }
    }
    const auto is_start = [&](std::size_t i) { return std::find(starts.begin(), starts.end(), i) != starts.end(); };
    const auto cut = [&](const auto& here) {
        for (std::size_t i = 1; i < kana.size() && starts.size() < count; ++i) {
            if (!is_start(i) && here(i)) {
                starts.insert(std::lower_bound(starts.begin(), starts.end(), i), i);
            }
        }
    };
    // More are said: rya, ryu and ryo are two (a slip of the dictionary's),
    // then the n, the small kana, whatever is left.
    cut([&](std::size_t i) { return small_vowel(kana[i].code) && kana[i - 1].code == 0x308a; });
    cut([&](std::size_t i) { return kana[i].code == kana_n; });
    cut([&](std::size_t i) { return small_vowel(kana[i].code); });
    cut([](std::size_t) { return true; });
    // Fewer are said: the n goes with the one before, then the last ones.
    for (std::size_t s = starts.size(); s-- > 1 && starts.size() > count;) {
        if (kana[starts[s]].code == kana_n) {
            starts.erase(starts.begin() + static_cast<std::ptrdiff_t>(s));
        }
    }
    if (starts.size() > count) {
        starts.resize(count);
    }
    std::vector<std::string> out;
    for (std::size_t s = 0; s < starts.size(); ++s) {
        const std::size_t from = kana[starts[s]].at;
        const std::size_t to = s + 1 < starts.size() ? kana[starts[s + 1]].at : word.size();
        out.emplace_back(word.substr(from, to - from));
    }
    out.resize(count); // more than there are kana: nothing is written for them
    return out;
}

std::vector<std::string> syllable_labels(std::span<const engine::SpeechSyllable> syllables, std::string_view language)
{
    std::vector<std::string> out;
    out.reserve(syllables.size());
    for (const auto& s : syllables) {
        out.push_back(s.text);
    }
    for (std::size_t from = 0, to = 0; is_japanese(language) && from < syllables.size(); from = to) {
        std::string word;
        for (to = from; to < syllables.size() && syllables[to].word == syllables[from].word; ++to) {
            word += syllables[to].text;
        }
        // A word with nothing to sing in it stands before or after this one.
        std::size_t begin = 0;
        std::vector<std::string> parts;
        std::size_t end = 0;
        for (; begin <= word.size() && parts.empty(); begin = end + 1) {
            end = std::min(word.find(' ', begin), word.size());
            parts = split_kana(std::string_view(word).substr(begin, end - begin), to - from);
            if (!parts.empty()) {
                parts.front().insert(0, word, 0, begin);
                parts.back().append(word, end);
                std::move(parts.begin(), parts.end(), out.begin() + static_cast<std::ptrdiff_t>(from));
                break;
            }
        }
    }
    for (auto& label : out) {
        if (label.empty()) {
            label = "-";
        }
        shorten_label(label);
    }
    return out;
}

std::optional<std::size_t> syllable_at(std::span<const engine::SpeechSyllable> syllables, double position) noexcept
{
    if (syllables.empty()) {
        return std::nullopt;
    }
    const auto next = std::upper_bound(
        syllables.begin(), syllables.end(), position,
        [](double p, const engine::SpeechSyllable& s) { return p < static_cast<double>(s.start); });
    return next == syllables.begin() ? 0 : static_cast<std::size_t>(next - syllables.begin()) - 1;
}

std::vector<std::size_t> sounding_syllables(std::span<const engine::SpeechSyllable> syllables,
                                            const std::vector<Playhead>& heads)
{
    std::vector<std::size_t> out;
    for (const auto& h : heads) {
        if (const auto i = syllable_at(syllables, h.position)) {
            out.push_back(*i);
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// ---------------------------------------------------------------------------
// The line

bool needs_kana(std::string_view language, std::string_view text, bool kanji_read) noexcept
{
    if (!is_japanese(language)) {
        return false;
    }
    const auto byte = [&](std::size_t i) { return i < text.size() ? static_cast<unsigned char>(text[i]) : 0u; };
    for (std::size_t i = 0; i < text.size(); ++i) {
        const unsigned c = byte(i);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
            return true;
        }
        if (kanji_read) {
            continue;
        }
        if (c == 0xf0 && byte(i + 1) >= 0xa0) { // U+20000 on: rare kanji (emoji are U+1Fxxx)
            return true;
        }
        if (c >= 0xe3 && c <= 0xe9 && byte(i + 1) >= 0x80 && byte(i + 2) >= 0x80) {
            const unsigned code = (c & 0x0fu) << 12 | (byte(i + 1) & 0x3fu) << 6 | (byte(i + 2) & 0x3fu);
            if ((code >= 0x3400 && code <= 0x4dbf) || (code >= 0x4e00 && code <= 0x9fff)) {
                return true;
            }
        }
    }
    return false;
}

bool reads_kanji(std::string_view voice) noexcept
{
    return voice.starts_with("neural/");
}

std::string speech_error_text(std::string_view error)
{
    if (error.starts_with("no voice") && error.find("Japanese dictionary") != std::string_view::npos) {
        return "THIS VOICE NEEDS THE JAPANESE DICTIONARY: GET VOICES JAPANESE"; // issue #396
    }
    if (error.starts_with("no voice") && error.find("isn't installed") != std::string_view::npos) {
        return "THIS VOICE ISN'T INSTALLED: NEW WORDS NEED IT, OR ANOTHER VOICE";
    }
    if (error.starts_with("no voice")) {
        return "THIS VOICE ISN'T ON THIS MACHINE: CHOOSE ANOTHER";
    }
    if (error.starts_with("no language")) {
        return "THIS LANGUAGE ISN'T ON THIS MACHINE: CHOOSE ANOTHER";
    }
    if (error.starts_with("the text is longer")) {
        return "THE TEXT IS TOO LONG: MAKE IT SHORTER";
    }
    if (error.find("UTF-8") != std::string_view::npos) {
        return "THE TEXT HAS LETTERS THAT CAN'T BE READ: TYPE IT AGAIN";
    }
    if (error == "out of memory") {
        return "NOT ENOUGH MEMORY TO MAKE THESE WORDS";
    }
    return "THESE WORDS COULDN'T BE MADE: TRY OTHERS";
}

SpeechLine speech_line(const SpeechLineInput& in)
{
    using Kind = SpeechLine::Kind;
    if (in.settings == nullptr) {
        return {};
    }
    if (needs_kana(in.settings->language, in.text, in.japanese_dictionary) && !reads_kanji(in.settings->voice)) {
        return {std::string(kana_hint), Kind::hint};
    }
    if (engine::speech_text_id(in.text) == 0) {
        return {"TYPE THE WORDS TO SING", Kind::info};
    }
    switch (in.wait) {
    case SpeechWait::failed: return {speech_error_text(in.error), Kind::error};
    case SpeechWait::cannot: return {"NEW WORDS CAN'T BE MADE ON THIS DEVICE", Kind::error};
    case SpeechWait::waiting:
    case SpeechWait::making:
        return {in.behind > 1 ? "MAKING THE WORDS: " + std::to_string(in.behind) + " TEXTS TO GO" : "MAKING THE WORDS",
                Kind::busy};
    case SpeechWait::none: break;
    }
    if (in.voice_missing) {
        return {"THIS VOICE ISN'T INSTALLED: IT PLAYS THE SAVED WORDS", Kind::hint};
    }
    if (in.language_missing) {
        return {"THIS LANGUAGE ISN'T INSTALLED: IT PLAYS THE SAVED WORDS", Kind::hint};
    }
    if (in.clip_text) {
        return {"THE CLIP PLAYING SINGS ITS OWN TEXT", Kind::info};
    }
    if (in.syllables == 0) {
        return {"NOTHING HERE CAN BE SAID IN THIS LANGUAGE", Kind::hint};
    }
    if (std::string_view(in.settings->voice).starts_with("neural/")) {
        // Issue #392 (ADR 0415): every Piper voice may be installed, whatever
        // its licence; the VOICE list marks the restricted ones.
        return {std::string(neural_licence_note), Kind::hint};
    }
    const std::string n = std::to_string(in.syllables) + (in.syllables == 1 ? " SYLLABLE" : " SYLLABLES");
    return {n + (in.settings->words == engine::SpeechWords::phrase_loop ? ": EACH NOTE SAYS THEM ALL, OVER AND OVER"
                 : in.settings->words == engine::SpeechWords::phrase ? ": EACH NOTE SAYS THEM ALL"
                                                                      : ": ONE A NOTE"),
            Kind::info};
}

// ---------------------------------------------------------------------------
// The voices and the languages

PickListLayout layout_pick_list(const Rect& area, bool extra)
{
    using namespace pick_list;
    PickListLayout l;
    if (area.empty()) {
        return l;
    }
    int right = area.right();
    const auto key = [&](int w) {
        const Rect r{right - w, area.y, w, key_h};
        right = r.x - gap;
        return r;
    };
    l.close = key(close_w);
    if (extra) {
        l.extra = key(extra_w);
    }
    l.down = key(page_w);
    l.up = key(page_w);
    l.title = {area.x, area.y, title_w, key_h};
    l.search = {l.title.right() + gap, area.y, std::max(0, right - l.title.right() - gap), key_h};
    const int columns = std::max(1, (area.w + gap) / (cell_w + gap));
    const int rows = std::max(1, (area.h - key_h) / (key_h + gap));
    const int w = (area.w - (columns - 1) * gap) / columns;
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < columns; ++c) {
            l.cells.push_back({area.x + c * (w + gap), area.y + (r + 1) * (key_h + gap), w, key_h});
        }
    }
    return l;
}

void PickList::open(std::vector<PickItem> items, std::string chosen)
{
    items_ = std::move(items);
    chosen_ = std::move(chosen);
    search("");
}

void PickList::set_cells(std::size_t cells)
{
    cells = std::max<std::size_t>(1, cells);
    if (cells != cells_) {
        cells_ = cells;
        show_chosen();
    }
}

void PickList::search(std::string_view query)
{
    const std::string q = lower(query);
    found_.clear();
    for (std::size_t i = 0; i < items_.size(); ++i) {
        if (lower(items_[i].name).find(q) != std::string::npos || lower(items_[i].id).find(q) != std::string::npos) {
            found_.push_back(i);
        }
    }
    show_chosen();
}

void PickList::show_chosen()
{
    page_ = 0;
    for (std::size_t i = 0; i < found_.size(); ++i) {
        if (items_[found_[i]].id == chosen_) {
            page_ = static_cast<int>(i / cells_);
        }
    }
}

void PickList::turn(int by)
{
    page_ = std::clamp(page_ + by, 0, pages() - 1);
}

int PickList::pages() const noexcept
{
    return std::max(1, static_cast<int>((found_.size() + cells_ - 1) / cells_));
}

const PickItem* PickList::at(std::size_t cell) const noexcept
{
    const std::size_t i = static_cast<std::size_t>(page_) * cells_ + cell;
    return cell < cells_ && i < found_.size() ? &items_[found_[i]] : nullptr;
}

const PickItem* next_item(const std::vector<PickItem>& items, std::string_view id) noexcept
{
    if (items.empty()) {
        return nullptr;
    }
    const auto it = std::find_if(items.begin(), items.end(), [&](const PickItem& i) { return i.id == id; });
    return it == items.end() || it + 1 == items.end() ? &items.front() : &*(it + 1);
}

std::string item_name(const std::vector<PickItem>& items, std::string_view id)
{
    const auto it = std::find_if(items.begin(), items.end(), [&](const PickItem& i) { return i.id == id; });
    return it == items.end() ? std::string(id) : it->name;
}

std::string_view pitch_range(double hz) noexcept
{
    if (!(hz > 0.0)) { // NaN too
        return {};
    }
    return hz < pitch_low_below ? "LOW" : hz < pitch_high_from ? "MID" : "HIGH";
}

namespace {
// " · " in UTF-8, as the step grid's usage line has it.
constexpr std::string_view range_gap = " \xc2\xb7 ";
} // namespace

std::string pick_detail(const PickItem& item)
{
    if (item.range.empty()) {
        return item.detail;
    }
    return item.detail.empty() ? item.range : item.detail + std::string(range_gap) + item.range;
}

std::string voice_button_text(const std::vector<PickItem>& voices, std::string_view id)
{
    const auto it = std::find_if(voices.begin(), voices.end(), [&](const PickItem& i) { return i.id == id; });
    if (it == voices.end()) {
        return std::string(id);
    }
    return it->range.empty() ? it->name : it->name + std::string(range_gap) + it->range;
}

PickItem language_item(std::string_view id, std::string_view name, bool from_pack)
{
    const auto upper = [](std::string_view s) { // ASCII: an accent stays as it is
        std::string out(s);
        for (char& c : out) {
            c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
        }
        return out;
    };
    PickItem item{std::string(id), upper(name), upper(id), {}, {}, {}};
    if (from_pack) {
        item.detail += std::string(range_gap) + std::string(pack_language_mark);
    }
    return item;
}

void order_voices(std::vector<PickItem>& voices, std::span<const PickItem> languages)
{
    const auto language_name = [&](const std::string& id) {
        const std::string want = lower(id);
        for (const PickItem& l : languages) {
            if (lower(l.id) == want) {
                return l.name;
            }
        }
        std::string up(id);
        for (char& c : up) {
            c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
        }
        return up;
    };
    struct Keyed {
        bool neural;
        std::string language;
        PickItem item;
    };
    std::vector<Keyed> keyed;
    keyed.reserve(voices.size());
    for (PickItem& v : voices) {
        const bool neural = !v.language.empty();
        keyed.push_back({neural, neural ? language_name(v.language) : std::string(), std::move(v)});
    }
    std::ranges::stable_sort(keyed, [](const Keyed& a, const Keyed& b) {
        return std::tie(a.neural, a.language, a.item.name, a.item.id)
               < std::tie(b.neural, b.language, b.item.name, b.item.id);
    });
    voices.clear();
    for (Keyed& k : keyed) {
        voices.push_back(std::move(k.item));
    }
}

// ---------------------------------------------------------------------------
// The sound before SPEECH

void SoundsBefore::keep(std::size_t track, engine::SoundSlot slot, const engine::SamplerSound& s)
{
    if (track >= max_tracks) {
        return;
    }
    auto& kept = kept_[track][slot_index(slot)];
    kept.reset();
    if (s.osc.on() || s.speech != nullptr || s.keymap != nullptr || s.sample != nullptr || s.source != nullptr) {
        kept = s;
    }
}

void SoundsBefore::drop(std::size_t track, engine::SoundSlot slot) noexcept
{
    if (track < max_tracks) {
        kept_[track][slot_index(slot)].reset();
    }
}

void SoundsBefore::clear() noexcept
{
    for (auto& track : kept_) {
        for (auto& sound : track) {
            sound.reset();
        }
    }
}

bool SoundsBefore::has(std::size_t track, engine::SoundSlot slot) const noexcept
{
    return track < max_tracks && kept_[track][slot_index(slot)].has_value();
}

std::optional<engine::SamplerSound> SoundsBefore::take(std::size_t track, engine::SoundSlot slot)
{
    if (track >= max_tracks) {
        return std::nullopt;
    }
    return std::exchange(kept_[track][slot_index(slot)], std::nullopt);
}

// ---------------------------------------------------------------------------
// Rendering

SpeechWork::~SpeechWork()
{
    {
        const std::lock_guard lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void SpeechWork::run()
{
    std::unique_lock lock(mutex_);
    while (true) {
        wake_.wait(lock, [this] { return stop_ || todo_.has_value(); });
        if (stop_) {
            return;
        }
        const engine::SpeechRequest request = *todo_;
        todo_.reset();
        lock.unlock();
        Result result;
        try {
            result = render_(request);
        } catch (const std::exception&) {
            result = {nullptr, "out of memory"};
        }
        lock.lock();
        done_ = std::move(result);
    }
}

void SpeechWork::update(double now_ms, const Missing& missing, const Add& add)
{
    if (making_) {
        std::optional<Result> result;
        {
            const std::lock_guard lock(mutex_);
            result = std::exchange(done_, std::nullopt);
        }
        if (result) {
            if (result->speech != nullptr) {
                add(*making_, result->speech);
            } else {
                failed_.emplace_back(*making_, result->error);
            }
            making_.reset();
            polled_ms_ = -1.0e9; // the next at once
        }
    }
    if (now_ms - polled_ms_ < poll_ms) {
        return;
    }
    polled_ms_ = now_ms;
    auto wanted = missing();
    std::erase_if(wanted, [this](const engine::SpeechRequest& q) {
        return std::any_of(failed_.begin(), failed_.end(), [&](const auto& f) { return f.first == q; });
    });
    behind_ = wanted.size();
    if (wanted.empty() || making_ || render_ == nullptr) {
        return;
    }
    making_ = wanted.front();
    {
        const std::lock_guard lock(mutex_);
        todo_ = making_;
    }
    if (!thread_.joinable()) {
        thread_ = std::thread([this] { run(); });
    }
    wake_.notify_one();
}

void SpeechWork::forget()
{
    failed_.clear();
    polled_ms_ = -1.0e9;
}

SpeechWait SpeechWork::wait_of(const engine::SpeechRequest& request) const
{
    if (render_ == nullptr) {
        return SpeechWait::cannot;
    }
    if (making_ && *making_ == request) {
        return SpeechWait::making;
    }
    const bool failed = std::any_of(failed_.begin(), failed_.end(), [&](const auto& f) { return f.first == request; });
    return failed ? SpeechWait::failed : SpeechWait::waiting;
}

std::string SpeechWork::error_of(const engine::SpeechRequest& request) const
{
    for (const auto& [failed, error] : failed_) {
        if (failed == request) {
            return error;
        }
    }
    return {};
}

} // namespace pun::ui
