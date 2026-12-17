// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Japanese through OpenJTalk (issue #395, ADR 0417); include/pun/speech/japanese.hpp.
//
// One OpenJTalk (MeCab with the dictionary loaded), behind a mutex. Each
// sentence goes through piper-plus's NJD pipeline (third_party/piper-plus/
// openjtalk_api.c) to full-context labels, which give both voice families'
// phonemes; the structure behind the labels (JPCommonLabel: phoneme, mora,
// word, accent phrase) gives the morae and words.
//
// Upstream Piper's phonemes follow piper1-gpl's phonemize_japanese.py (its
// mapping and marks, read, not copied: the voice was trained on its output);
// piper-plus's tokens follow piper-plus's openjtalk_phonemize.cpp (MIT,
// third_party/piper-plus/LICENSE), which its runtime feeds its voices.

#include <pun/speech/japanese.hpp>
#include <pun/speech/speech.hpp>

#include "syllables.hpp"

#include <openjtalk_api.h>
#include <openjtalk_phonemize_utils.hpp>

#include <jpcommon.h>
#include <njd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pun::speech {

namespace {

namespace fs = std::filesystem;
using japanese::none;
using japanese::Span;

fs::path to_path(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }

// The one OpenJTalk, and the folder it reads.
struct Shared {
    std::mutex mutex;
    std::string folder;
    OpenJTalk* jtalk = nullptr;

    ~Shared() { release(); }
    void release() noexcept
    {
        if (jtalk != nullptr) {
            openjtalk_finalize(jtalk);
            jtalk = nullptr;
        }
    }
};

Shared& shared()
{
    static Shared s;
    return s;
}

// The dictionary's files there, each a file with something in it.
bool dictionary_files(const std::string& folder)
{
    if (folder.empty()) {
        return false;
    }
    try {
        const fs::path dir = to_path(folder);
        for (const char* name : {"sys.dic", "unk.dic", "matrix.bin", "char.bin"}) {
            std::error_code ec;
            const fs::path file = dir / name;
            if (!fs::is_regular_file(file, ec) || fs::file_size(file, ec) == 0 || ec) {
                return false;
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

// Loads it when it isn't; the mutex held.
bool load_locked(Shared& s)
{
    if (s.jtalk != nullptr) {
        return true;
    }
    if (!dictionary_files(s.folder)) {
        return false;
    }
    s.jtalk = openjtalk_initialize(s.folder.c_str());
    return s.jtalk != nullptr;
}

// ---- text ------------------------------------------------------------------------

void append_utf8(std::string& out, char32_t c)
{
    if (c < 0x80) {
        out += static_cast<char>(c);
    } else if (c < 0x800) {
        out += static_cast<char>(0xC0 | (c >> 6));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        out += static_cast<char>(0xE0 | (c >> 12));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (c >> 18));
        out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (c & 0x3F));
    }
}

// Python's str.isspace(), which piper1-gpl's sentence split and strip() use.
bool is_space(char32_t c) noexcept
{
    return (c >= 0x09 && c <= 0x0D) || (c >= 0x1C && c <= 0x20) || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
           c == 0x3000;
}

bool ends_sentence(char32_t c) noexcept
{
    return c == U'。' || c == U'．' || c == U'！' || c == U'？' || c == U'!' || c == U'?';
}

// Closing brackets and quotes that go with the sentence before them.
bool closes_sentence(char32_t c) noexcept
{
    return c == U'」' || c == U'』' || c == U'）' || c == U'】' || c == U'〉' || c == U'》' || c == U'”' ||
           c == U'’' || c == U'"' || c == U'\'' || c == U')' || c == U']' || is_space(c);
}

// Sentences as piper1-gpl splits them (_split_sentences): after a run of
// 。．！？!?, with the closing marks and spaces after it; each without the
// spaces around it, empty ones left out.
std::vector<Span> split_sentences(const std::vector<CodePoint>& text)
{
    std::vector<Span> out;
    const auto add = [&](std::size_t from, std::size_t to) {
        // [from, to) in code points, stripped
        while (from < to && is_space(text[from].value)) {
            ++from;
        }
        while (to > from && is_space(text[to - 1].value)) {
            --to;
        }
        if (from < to) {
            out.push_back({text[from].begin, text[to - 1].end});
        }
    };
    std::size_t start = 0;
    std::size_t i = 0;
    while (i < text.size()) {
        if (!ends_sentence(text[i].value)) {
            ++i;
            continue;
        }
        std::size_t j = i;
        while (j < text.size() && ends_sentence(text[j].value)) {
            ++j;
        }
        while (j < text.size() && closes_sentence(text[j].value)) {
            ++j;
        }
        add(start, j);
        start = j;
        i = j;
    }
    add(start, text.size());
    return out;
}

// ---- labels ----------------------------------------------------------------------

constexpr int no_feature = -50; // piper1-gpl's (ESPnet's) "xx"

std::optional<int> to_int(std::string_view s)
{
    int v = 0;
    const char* end = s.data() + s.size();
    const auto [p, ec] = std::from_chars(s.data(), end, v);
    if (ec != std::errc() || p != end) {
        return std::nullopt;
    }
    return v;
}

// One full-context label, the parts read here.
struct Label {
    std::string phone;
    std::optional<int> a1, a2, a3; // nullopt: "xx"
    std::optional<int> f1;
    std::optional<int> e3;
};

Label parse_label(std::string_view label)
{
    Label l;
    if (const auto minus = label.find('-'); minus != std::string_view::npos) {
        if (const auto plus = label.find('+', minus + 1); plus != std::string_view::npos) {
            l.phone = std::string(label.substr(minus + 1, plus - minus - 1));
        }
    }
    // A:a1+a2+a3/
    if (const auto a = label.find("/A:"); a != std::string_view::npos) {
        const auto end = label.find('/', a + 3);
        const std::string_view field = label.substr(a + 3, end == std::string_view::npos ? end : end - a - 3);
        const auto p1 = field.find('+');
        const auto p2 = p1 == std::string_view::npos ? p1 : field.find('+', p1 + 1);
        if (p2 != std::string_view::npos) {
            l.a1 = to_int(field.substr(0, p1));
            l.a2 = to_int(field.substr(p1 + 1, p2 - p1 - 1));
            l.a3 = to_int(field.substr(p2 + 1));
        }
    }
    // F:f1_
    if (const auto f = label.find("/F:"); f != std::string_view::npos) {
        const auto end = label.find('_', f + 3);
        if (end != std::string_view::npos) {
            l.f1 = to_int(label.substr(f + 3, end - f - 3));
        }
    }
    // E:e1_e2!e3_
    if (const auto bang = label.find('!'); bang != std::string_view::npos) {
        const auto end = label.find('_', bang + 1);
        if (end != std::string_view::npos) {
            l.e3 = to_int(label.substr(bang + 1, end - bang - 1));
        }
    }
    return l;
}

// ---- upstream Piper (phoneme_type "japanese") ----------------------------------------

// OpenJTalk's phone to IPA, as piper1-gpl's OPENJTALK_TO_IPA; each code point
// is a phoneme of its own.
const std::unordered_map<std::string, std::string>& openjtalk_to_ipa()
{
    static const std::unordered_map<std::string, std::string> map{
        {"a", "a"},    {"i", "i"},    {"u", "ɯ"},    {"e", "e"},    {"o", "o"},    {"k", "k"},
        {"ky", "kʲ"},  {"kw", "kʷ"},  {"g", "ɡ"},    {"gy", "ɡʲ"},  {"gw", "ɡʷ"},  {"s", "s"},
        {"sh", "ɕ"},   {"z", "z"},    {"j", "dʑ"},   {"t", "t"},    {"ts", "ts"},  {"ty", "tʲ"},
        {"ch", "tɕ"},  {"d", "d"},    {"dy", "dʲ"},  {"n", "n"},    {"ny", "nʲ"},  {"h", "h"},
        {"hy", "hʲ"},  {"f", "ɸ"},    {"b", "b"},    {"by", "bʲ"},  {"p", "p"},    {"py", "pʲ"},
        {"m", "m"},    {"my", "mʲ"},  {"y", "j"},    {"r", "ɾ"},    {"ry", "ɾʲ"},  {"w", "w"},
        {"v", "v"},    {"N", "ɴ"},    {"cl", "ʔ"},
    };
    return map;
}

// Devoiced vowels folded into voiced ones (piper1-gpl's default).
std::string fold_devoiced(const std::string& phone)
{
    if (phone.size() == 1 && std::strchr("AIUEO", phone[0]) != nullptr) {
        return std::string(1, static_cast<char>(phone[0] - 'A' + 'a'));
    }
    return phone;
}

bool mora_final(const std::string& folded)
{
    return folded == "a" || folded == "i" || folded == "u" || folded == "e" || folded == "o" || folded == "N" ||
           folded == "cl";
}

void push_code_points(std::vector<std::string>& out, std::string_view utf8)
{
    if (const auto cps = decode_utf8(utf8)) {
        for (const CodePoint& c : *cps) {
            out.emplace_back(utf8.substr(c.begin, c.end - c.begin));
        }
    }
}

// ---- one sentence ----------------------------------------------------------------------

std::string strip_devoicing_mark(std::string s)
{
    const std::string mark = "’";
    for (auto at = s.find(mark); at != std::string::npos; at = s.find(mark, at)) {
        s.erase(at, mark.size());
    }
    return s;
}

// Whether a reading is one or more ー and nothing else.
bool is_long_vowels(std::string_view s)
{
    const std::string_view mark = "ー";
    if (s.empty())
        return false;
    for (; !s.empty(); s.remove_prefix(mark.size()))
        if (!s.starts_with(mark))
            return false;
    return true;
}

// The sentence `text` (bytes [offset, ...) of the text read) through OpenJTalk;
// the mutex held. False with nothing to say.
bool read_sentence(OpenJTalk* jtalk, const std::string& text, std::size_t offset, japanese::Sentence& out)
{
    HTS_Label* labels = openjtalk_extract_fullcontext(jtalk, text.c_str());
    if (labels == nullptr) {
        return false;
    }
    std::vector<std::string> features;
    for (std::size_t i = 0; i < HTS_Label_get_size(labels); ++i) {
        const char* f = HTS_Label_get_string(labels, i);
        features.emplace_back(f != nullptr ? f : "");
    }
    HTS_Label_clear(labels);
    // [sil, phones..., sil]
    if (features.size() < 3) {
        return false;
    }
    std::vector<Label> parsed;
    parsed.reserve(features.size());
    for (const auto& f : features) {
        parsed.push_back(parse_label(f));
    }

    out.bytes = {offset, offset + text.size()};

    // The phones, with their morae, words and accent phrases from the
    // structure behind the labels (the same phones in the same order).
    const JPCommon* jpcommon = openjtalk_get_jpcommon(jtalk);
    const JPCommonLabel* structure = jpcommon != nullptr ? jpcommon->label : nullptr;
    const JPCommonLabelPhoneme* node = structure != nullptr ? structure->phoneme_head : nullptr;
    bool structured = node != nullptr;
    std::vector<const JPCommonLabelMora*> mora_of;
    for (std::size_t i = 1; i + 1 < parsed.size(); ++i) {
        const Label& l = parsed[i];
        japanese::Phone p;
        p.phone = l.phone;
        p.a1 = l.a1.value_or(0);
        p.a2 = l.a2.value_or(0);
        p.a3 = l.a3.value_or(0);
        out.phones.push_back(std::move(p));
        if (structured && node != nullptr && node->phoneme != nullptr && l.phone == node->phoneme) {
            mora_of.push_back(node->up);
            node = node->next;
        } else {
            structured = false;
        }
    }
    structured = structured && node == nullptr;
    if (!structured) {
        mora_of.assign(out.phones.size(), nullptr);
    }

    // Morae: phones in a row with the same mora; words and accent phrases by
    // their first mora.
    std::vector<const JPCommonLabelWord*> word_nodes;
    std::vector<const JPCommonLabelAccentPhrase*> phrases;
    for (std::size_t i = 0; i < out.phones.size(); ++i) {
        const JPCommonLabelMora* m = mora_of[i];
        if (m == nullptr || out.phones[i].phone == "pau") {
            continue;
        }
        if (i > 0 && mora_of[i - 1] == m && !out.morae.empty()) {
            out.morae.back().phones.end = i + 1;
            out.phones[i].mora = out.morae.size() - 1;
            continue;
        }
        japanese::Mora mora;
        mora.kana = m->mora != nullptr ? m->mora : "";
        mora.phones = {i, i + 1};
        if (const JPCommonLabelWord* w = m->up; w != nullptr) {
            const auto at = std::find(word_nodes.begin(), word_nodes.end(), w);
            mora.word = static_cast<std::size_t>(at - word_nodes.begin());
            if (at == word_nodes.end()) {
                word_nodes.push_back(w);
            }
            if (const JPCommonLabelAccentPhrase* ap = w->up; ap != nullptr) {
                const auto pa = std::find(phrases.begin(), phrases.end(), ap);
                mora.accent_phrase = static_cast<std::size_t>(pa - phrases.begin());
                if (pa == phrases.end()) {
                    phrases.push_back(ap);
                }
                mora.nucleus = ap->accent > 0 && out.phones[i].a1 == 0;
            }
        }
        out.phones[i].mora = out.morae.size();
        out.morae.push_back(std::move(mora));
    }

    // Words: their reading, and their text from NJD (the node with the same
    // reading, in order), found in the sentence where it is written as read.
    const NJD* njd = openjtalk_get_njd(jtalk);
    NJDNode* cursor = njd != nullptr ? njd->head : nullptr;
    std::size_t byte_cursor = 0;
    for (const JPCommonLabelWord* w : word_nodes) {
        japanese::Word word;
        const std::string pron = w->pron != nullptr ? w->pron : "";
        word.reading = strip_devoicing_mark(pron);
        for (NJDNode* n = cursor; n != nullptr; n = n->next) {
            const char* np = NJDNode_get_pron(n);
            if (np != nullptr && pron == np) {
                const char* s = NJDNode_get_string(n);
                word.text = s != nullptr ? s : "";
                cursor = n->next;
                // A node written and said as ー alone (MeCab's ー after
                // hiragana, ご+ー): JPCommon gives its morae to this word
                // (issue #435), so its text and reading are this word's too.
                // Not a う said ー (でしょ+う): said apart, as CLASSIC.
                while (cursor != nullptr) {
                    const char* lp = NJDNode_get_pron(cursor);
                    const char* ls = NJDNode_get_string(cursor);
                    if (lp == nullptr || ls == nullptr || !is_long_vowels(ls) ||
                        !is_long_vowels(strip_devoicing_mark(lp)))
                        break;
                    word.text += ls;
                    word.reading += strip_devoicing_mark(lp);
                    cursor = cursor->next;
                }
                break;
            }
        }
        if (!word.text.empty()) {
            if (const auto at = text.find(word.text, byte_cursor); at != std::string::npos) {
                word.bytes = {offset + at, offset + at + word.text.size()};
                byte_cursor = at + word.text.size();
            }
        }
        out.words.push_back(std::move(word));
    }

    // Upstream Piper's phonemes and marks (piper1-gpl's _phonemize_sentence),
    // over every label, the silences included.
    const auto& ipa = openjtalk_to_ipa();
    std::vector<Span> piper_of(out.phones.size());
    for (std::size_t li = 0; li < parsed.size(); ++li) {
        const Label& l = parsed[li];
        const std::string phone = fold_devoiced(l.phone);
        if (phone == "sil") {
            if (li == parsed.size() - 1) {
                out.question = l.e3.value_or(no_feature) == 1;
                out.piper.emplace_back(out.question ? "?" : ".");
            }
            continue;
        }
        const std::size_t pi = li - 1; // into phones: the first label is a silence
        const std::size_t begin = out.piper.size();
        if (phone == "pau") {
            out.piper.emplace_back(",");
            piper_of[pi] = {begin, out.piper.size()};
            continue;
        }
        if (const auto it = ipa.find(phone); it != ipa.end()) {
            push_code_points(out.piper, it->second);
        }
        piper_of[pi] = {begin, out.piper.size()};
        if (li + 1 >= parsed.size()) {
            continue;
        }
        const int a1 = l.a1.value_or(no_feature);
        const int a2 = l.a2.value_or(no_feature);
        const int a3 = l.a3.value_or(no_feature);
        const int f1 = l.f1.value_or(no_feature);
        const int a2_next = parsed[li + 1].a2.value_or(no_feature);
        if (a3 == 1 && a2_next == 1 && mora_final(phone)) {
            out.piper.emplace_back("#");
        } else if (a1 == 0 && a2_next == a2 + 1 && a2 != f1) {
            out.piper.emplace_back("↓");
        } else if (a2 == 1 && a2_next == 2) {
            out.piper.emplace_back("↑");
        }
    }

    // piper-plus's tokens (its openjtalk_phonemize.cpp): ^, the phones as
    // OpenJTalk gives them, _ for a pause, ] # [ by A1/A2 and the next
    // phone's A2 (0 when "xx", as its C wrapper reads them), the question
    // marker of the text's end or $, then the N variants.
    std::vector<std::string> tokens{"^"};
    std::vector<std::array<int, 3>> prosody{{0, 0, 0}};
    std::vector<Span> plus_of(out.phones.size());
    for (std::size_t i = 0; i < out.phones.size(); ++i) {
        const japanese::Phone& p = out.phones[i];
        const std::size_t begin = tokens.size();
        if (p.phone == "pau") {
            tokens.emplace_back("_");
            prosody.push_back({0, 0, 0});
            plus_of[i] = {begin, tokens.size()};
            continue;
        }
        tokens.push_back(p.phone);
        prosody.push_back({p.a1, p.a2, p.a3});
        plus_of[i] = {begin, tokens.size()};
        const int a2_next = i + 1 < out.phones.size() ? out.phones[i + 1].a2 : -1;
        if (p.a1 == 0 && a2_next == p.a2 + 1) {
            tokens.emplace_back("]");
            prosody.push_back({0, 0, 0});
        }
        if (p.a2 == p.a3 && a2_next == 1) {
            tokens.emplace_back("#");
            prosody.push_back({0, 0, 0});
        }
        if (p.a2 == 1 && a2_next == 2) {
            tokens.emplace_back("[");
            prosody.push_back({0, 0, 0});
        }
    }
    tokens.push_back(piper::getQuestionType(text));
    prosody.push_back({0, 0, 0});
    piper::applyNPhonemeRules(tokens);
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        japanese::PlusToken t;
        t.token = tokens[i];
        if (const auto it = piper::phonemeToPua.find(t.token); it != piper::phonemeToPua.end()) {
            append_utf8(t.symbol, it->second);
        } else {
            t.symbol = t.token;
        }
        t.a1 = prosody[i][0];
        t.a2 = prosody[i][1];
        t.a3 = prosody[i][2];
        out.plus.push_back(std::move(t));
    }

    // Each phone's and each mora's spans in both, and the kana.
    for (std::size_t i = 0; i < out.phones.size(); ++i) {
        out.phones[i].piper = piper_of[i];
        out.phones[i].plus = plus_of[i];
    }
    for (japanese::Mora& m : out.morae) {
        m.piper = {piper_of[m.phones.begin].begin, piper_of[m.phones.end - 1].end};
        m.plus = {plus_of[m.phones.begin].begin, plus_of[m.phones.end - 1].end};
    }
    for (const japanese::Phone& p : out.phones) {
        if (p.mora == none) {
            out.kana += "、";
        } else if (out.morae[p.mora].phones.begin == static_cast<std::size_t>(&p - out.phones.data())) {
            out.kana += out.morae[p.mora].kana;
        }
    }
    return !out.phones.empty();
}

} // namespace

void set_japanese_dictionary(const std::string& folder)
{
    Shared& s = shared();
    const std::lock_guard lock(s.mutex);
    if (folder != s.folder || folder.empty()) {
        s.release();
    }
    s.folder = folder;
}

bool japanese_available()
{
    try {
        Shared& s = shared();
        const std::lock_guard lock(s.mutex);
        return load_locked(s);
    } catch (...) {
        return false;
    }
}

namespace japanese {

Result read(std::string_view text)
{
    Result r;
    try {
        if (text.size() > max_text_bytes) {
            r.message = "the text is longer than " + std::to_string(max_text_bytes) + " bytes";
            return r;
        }
        const auto characters = decode_utf8(text);
        if (!characters) {
            r.message = "the text isn't UTF-8";
            return r;
        }
        Shared& s = shared();
        const std::lock_guard lock(s.mutex);
        if (!load_locked(s)) {
            r.message = s.folder.empty() ? "no Japanese dictionary" : "the Japanese dictionary doesn't load";
            return r;
        }
        for (const Span& span : split_sentences(*characters)) {
            const std::string sentence(text.substr(span.begin, span.end - span.begin));
            Sentence out;
            if (read_sentence(s.jtalk, sentence, span.begin, out)) {
                r.sentences.push_back(std::move(out));
            }
        }
        r.ok = true;
        return r;
    } catch (...) {
        r.sentences.clear();
        r.message = "out of memory";
        return r;
    }
}

} // namespace japanese
} // namespace pun::speech
