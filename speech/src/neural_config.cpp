// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// A Piper voice's .onnx.json and its phoneme ids (issue #348).

#include "neural.hpp"
#include "syllables.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace pun::speech::neural {

const Json* Json::find(std::string_view key) const noexcept
{
    if (type != Type::object)
        return nullptr;
    for (std::size_t i = 0; i < keys.size(); ++i)
        if (keys[i] == key)
            return &items[i];
    return nullptr;
}

namespace {

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    std::optional<Json> document()
    {
        Json value;
        if (!parse(value, 0))
            return std::nullopt;
        space();
        if (at_ != text_.size())
            return std::nullopt;
        return value;
    }

private:
    void space()
    {
        while (at_ < text_.size() && (text_[at_] == ' ' || text_[at_] == '\t' || text_[at_] == '\n' || text_[at_] == '\r'))
            ++at_;
    }

    bool eat(char c)
    {
        space();
        if (at_ < text_.size() && text_[at_] == c) {
            ++at_;
            return true;
        }
        return false;
    }

    bool word(std::string_view w)
    {
        if (text_.substr(at_, w.size()) != w)
            return false;
        at_ += w.size();
        return true;
    }

    static void put_utf8(char32_t c, std::string& out)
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

    bool hex4(char32_t& out)
    {
        if (at_ + 4 > text_.size())
            return false;
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[at_++];
            out <<= 4;
            if (c >= '0' && c <= '9')
                out |= static_cast<char32_t>(c - '0');
            else if (c >= 'a' && c <= 'f')
                out |= static_cast<char32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                out |= static_cast<char32_t>(c - 'A' + 10);
            else
                return false;
        }
        return true;
    }

    bool string(std::string& out)
    {
        if (!eat('"'))
            return false;
        while (at_ < text_.size()) {
            const char c = text_[at_++];
            if (c == '"')
                return true;
            if (static_cast<unsigned char>(c) < 0x20)
                return false;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (at_ >= text_.size())
                return false;
            switch (text_[at_++]) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                char32_t c1 = 0;
                if (!hex4(c1))
                    return false;
                if (c1 >= 0xD800 && c1 <= 0xDBFF) { // a surrogate pair
                    char32_t c2 = 0;
                    if (!word("\\u") || !hex4(c2) || c2 < 0xDC00 || c2 > 0xDFFF)
                        return false;
                    c1 = 0x10000 + ((c1 - 0xD800) << 10) + (c2 - 0xDC00);
                } else if (c1 >= 0xDC00 && c1 <= 0xDFFF) {
                    return false;
                }
                put_utf8(c1, out);
                break;
            }
            default: return false;
            }
        }
        return false;
    }

    bool parse(Json& out, int depth)
    {
        if (depth > 64)
            return false;
        space();
        if (at_ >= text_.size())
            return false;
        const char c = text_[at_];
        if (c == '{') {
            ++at_;
            out.type = Json::Type::object;
            if (eat('}'))
                return true;
            do {
                std::string key;
                Json value;
                if (!string(key) || !eat(':') || !parse(value, depth + 1))
                    return false;
                out.keys.push_back(std::move(key));
                out.items.push_back(std::move(value));
            } while (eat(','));
            return eat('}');
        }
        if (c == '[') {
            ++at_;
            out.type = Json::Type::array;
            if (eat(']'))
                return true;
            do {
                Json value;
                if (!parse(value, depth + 1))
                    return false;
                out.items.push_back(std::move(value));
            } while (eat(','));
            return eat(']');
        }
        if (c == '"') {
            out.type = Json::Type::string;
            return string(out.string);
        }
        if (word("true")) {
            out.type = Json::Type::boolean;
            out.boolean = true;
            return true;
        }
        if (word("false")) {
            out.type = Json::Type::boolean;
            return true;
        }
        if (word("null"))
            return true;
        // A number: JSON's own grammar, read by strtod from a copy.
        const std::size_t start = at_;
        if (at_ < text_.size() && text_[at_] == '-')
            ++at_;
        while (at_ < text_.size()
               && ((text_[at_] >= '0' && text_[at_] <= '9') || text_[at_] == '.' || text_[at_] == 'e' || text_[at_] == 'E'
                   || text_[at_] == '+' || text_[at_] == '-'))
            ++at_;
        if (at_ == start || at_ - start > 64)
            return false;
        const std::string number(text_.substr(start, at_ - start));
        char* end = nullptr;
        out.number = std::strtod(number.c_str(), &end);
        if (end != number.c_str() + number.size() || !std::isfinite(out.number))
            return false;
        out.type = Json::Type::number;
        return true;
    }

    std::string_view text_;
    std::size_t at_ = 0;
};

const Json* path(const Json& root, std::initializer_list<std::string_view> keys)
{
    const Json* at = &root;
    for (std::string_view key : keys) {
        at = at->find(key);
        if (at == nullptr)
            return nullptr;
    }
    return at;
}

double number_at(const Json& root, std::initializer_list<std::string_view> keys, double otherwise)
{
    const Json* j = path(root, keys);
    return j != nullptr && j->type == Json::Type::number ? j->number : otherwise;
}

std::string string_at(const Json& root, std::initializer_list<std::string_view> keys)
{
    const Json* j = path(root, keys);
    return j != nullptr && j->type == Json::Type::string ? j->string : std::string();
}

bool whole(double n)
{
    return n >= 0.0 && n < 1.0e9 && std::floor(n) == n;
}

// The letters eSpeak NG writes precomposed that decompose under NFD: the
// letter, then its combining mark. Others are their own decomposition.
struct Decomposed {
    char32_t from;
    char32_t base;
    char32_t mark;
};
constexpr Decomposed decompositions[] = {
    {U'ã', U'a', U'̃'}, {U'ç', U'c', U'̧'}, {U'é', U'e', U'́'},
    {U'è', U'e', U'̀'}, {U'ñ', U'n', U'̃'}, {U'õ', U'o', U'̃'},
    {U'ĩ', U'i', U'̃'}, {U'ũ', U'u', U'̃'}, {U'ẽ', U'e', U'̃'},
    {U'ỹ', U'y', U'̃'}, {U'á', U'a', U'́'}, {U'í', U'i', U'́'},
    {U'ó', U'o', U'́'}, {U'ú', U'u', U'́'}, {U'à', U'a', U'̀'},
    {U'ü', U'u', U'̈'}, {U'ö', U'o', U'̈'}, {U'ä', U'a', U'̈'},
    {U'ë', U'e', U'̈'}, {U'ï', U'i', U'̈'}, {U'â', U'a', U'̂'},
    {U'ê', U'e', U'̂'}, {U'ô', U'o', U'̂'}, {U'ā', U'a', U'̄'},
    {U'ē', U'e', U'̄'}, {U'ī', U'i', U'̄'}, {U'ō', U'o', U'̄'},
    {U'ū', U'u', U'̄'}, {U'ǎ', U'a', U'̌'}, {U'ě', U'e', U'̌'},
    {U'ǐ', U'i', U'̌'}, {U'ǒ', U'o', U'̌'}, {U'ǔ', U'u', U'̌'},
};

} // namespace

std::optional<Json> parse_json(std::string_view text)
{
    if (text.starts_with("\xEF\xBB\xBF")) // a byte order mark
        text.remove_prefix(3);
    return Parser(text).document();
}

std::optional<VoiceConfig> read_config(std::string_view json, std::string* error)
{
    const auto fail = [&](std::string message) -> std::optional<VoiceConfig> {
        if (error != nullptr)
            *error = std::move(message);
        return std::nullopt;
    };
    const auto root = parse_json(json);
    if (!root || root->type != Json::Type::object)
        return fail("the voice's .onnx.json isn't JSON");
    VoiceConfig c;
    c.sample_rate = number_at(*root, {"audio", "sample_rate"}, 0.0);
    if (!(c.sample_rate >= 8000.0 && c.sample_rate <= 96000.0))
        return fail("the voice's .onnx.json has no sample rate");
    c.quality = string_at(*root, {"audio", "quality"});
    c.dataset = string_at(*root, {"dataset"});
    if (const std::string v = string_at(*root, {"espeak", "voice"}); !v.empty())
        c.espeak_voice = v;
    // The phonemes it reads (issue #396, ADR 0417): eSpeak NG's, OpenJTalk's
    // (upstream Piper's Japanese voices) or piper-plus's, in the languages of
    // its language_id_map that are here (Japanese, and #398's others).
    const std::string type = string_at(*root, {"phoneme_type"});
    if (type == "japanese") {
        c.phonemes = Phonemes::japanese;
        c.espeak_voice = "ja";
    } else if (type == "multilingual" || type == "bilingual") {
        c.phonemes = Phonemes::plus;
        c.espeak_voice = "ja";
        const Json* languages = root->find("language_id_map");
        if (languages == nullptr && type == "bilingual") {
            c.plus_languages = {{"ja", 0}, {"en", 1}}; // piper-plus's ja+en default
        } else if (languages != nullptr && languages->type == Json::Type::object) {
            for (const plus::LanguageInfo& l : plus::languages())
                if (const Json* id = languages->find(l.code); id != nullptr && id->type == Json::Type::number
                                                              && whole(id->number) && id->number >= 0.0)
                    c.plus_languages.emplace_back(std::string(l.code), static_cast<std::int64_t>(id->number));
        }
        if (c.plus_languages.empty())
            return fail("the voice speaks none of the languages here (ja, en, zh, es, fr, pt in its language_id_map)");
        c.language_id = c.plus_languages.front().second;
        c.espeak_voice = c.plus_languages.front().first;
    } else if (!type.empty() && type != "espeak") {
        return fail("the voice reads phonemes of another kind (" + type + "), not eSpeak NG's");
    }
    c.noise_scale = number_at(*root, {"inference", "noise_scale"}, c.noise_scale);
    c.length_scale = number_at(*root, {"inference", "length_scale"}, c.length_scale);
    c.noise_w = number_at(*root, {"inference", "noise_w"}, c.noise_w);
    if (!(c.length_scale > 0.05 && c.length_scale < 20.0))
        c.length_scale = 1.0;
    const double speakers = number_at(*root, {"num_speakers"}, 1.0);
    c.speakers = whole(speakers) && speakers >= 1.0 && speakers <= 100000.0 ? static_cast<int>(speakers) : 1;
    if (const Json* map = root->find("speaker_id_map"); map != nullptr && map->type == Json::Type::object)
        for (std::size_t i = 0; i < map->keys.size(); ++i)
            if (map->items[i].type == Json::Type::number && whole(map->items[i].number)
                && map->items[i].number < c.speakers)
                c.speaker_ids.emplace_back(map->keys[i], static_cast<std::int64_t>(map->items[i].number));
    std::ranges::sort(c.speaker_ids);

    const Json* map = root->find("phoneme_id_map");
    if (map == nullptr || map->type != Json::Type::object)
        return fail("the voice's .onnx.json has no phoneme_id_map");
    for (std::size_t i = 0; i < map->keys.size(); ++i) {
        const auto points = decode_utf8(map->keys[i]);
        const Json& ids = map->items[i];
        if (!points || points->size() != 1 || ids.type != Json::Type::array || ids.items.empty())
            continue; // Piper's maps have one code point a key
        std::vector<std::int64_t> list;
        for (const Json& id : ids.items)
            if (id.type == Json::Type::number && whole(id.number))
                list.push_back(static_cast<std::int64_t>(id.number));
        if (list.size() == ids.items.size())
            c.phoneme_ids[(*points)[0].value] = std::move(list);
    }
    for (char32_t needed : {U'^', U'_', U'$'})
        if (!c.phoneme_ids.contains(needed))
            return fail("the voice's phoneme_id_map lacks ^, _ or $");
    return c;
}

namespace {

bool add_id(const VoiceConfig& config, char32_t c, std::vector<std::int64_t>& ids)
{
    const auto found = config.phoneme_ids.find(c);
    if (found == config.phoneme_ids.end())
        return false;
    ids.insert(ids.end(), found->second.begin(), found->second.end());
    return true;
}

} // namespace

void begin_ids(const VoiceConfig& config, std::vector<std::int64_t>& ids)
{
    add_id(config, U'^', ids);
    add_id(config, U'_', ids);
}

void end_ids(const VoiceConfig& config, std::vector<std::int64_t>& ids)
{
    add_id(config, U'$', ids);
}

std::vector<std::int64_t> phoneme_ids(const VoiceConfig& config, std::string_view phonemes)
{
    std::vector<std::int64_t> ids;
    begin_ids(config, ids);
    append_ids(config, phonemes, ids);
    end_ids(config, ids);
    return ids;
}

std::size_t append_ids(const VoiceConfig& config, std::string_view phonemes, std::vector<std::int64_t>& ids)
{
    const std::size_t first = ids.size();
    const auto add = [&](char32_t c) { return add_id(config, c, ids); };
    const auto pad = [&] { add(U'_'); };
    const auto points = decode_utf8(phonemes);
    if (points)
        for (const CodePoint& point : *points) {
            const auto d = std::ranges::find(decompositions, point.value, &Decomposed::from);
            if (d != std::end(decompositions) && config.phoneme_ids.contains(d->base)) {
                add(d->base);
                pad();
                if (add(d->mark))
                    pad();
            } else if (add(point.value)) {
                pad();
            }
        }
    return first;
}

JapaneseIds japanese_ids(const VoiceConfig& config, const japanese::Sentence& sentence)
{
    JapaneseIds out;
    auto& ids = out.ids;
    const auto ids_of = [&](std::string_view symbol) -> const std::vector<std::int64_t>* {
        const auto points = decode_utf8(symbol);
        if (!points || points->size() != 1)
            return nullptr;
        const auto found = config.phoneme_ids.find((*points)[0].value);
        return found != config.phoneme_ids.end() ? &found->second : nullptr;
    };
    // Where each of the inventory's entries' ids begin (one more: the end).
    std::vector<std::size_t> at;

    if (config.phonemes == Phonemes::plus) {
        static const std::vector<std::int64_t> nothing;
        const auto or_nothing = [&](std::string_view symbol) -> const std::vector<std::int64_t>& {
            const auto* list = ids_of(symbol);
            return list != nullptr ? *list : nothing;
        };
        const auto& pad = or_nothing("_");
        auto& prosody = out.prosody;
        const auto add = [&](const std::vector<std::int64_t>& list, int a1, int a2, int a3) {
            ids.insert(ids.end(), list.begin(), list.end());
            for (std::size_t i = 0; i < list.size(); ++i)
                prosody.insert(prosody.end(), {std::int64_t{a1}, std::int64_t{a2}, std::int64_t{a3}});
        };
        add(or_nothing("^"), 0, 0, 0);
        add(pad, 0, 0, 0);
        const std::size_t tokens = sentence.plus.size();
        // The first token is ^ and the last $ (the wrapper, laid out here),
        // or a question marker: a token like the others, then $, as
        // piper-plus's training data has them (piper_plus_g2p's tokens,
        // prepare_multilingual_dataset's _post_process_ids).
        const bool wrapped_end = tokens > 0 && sentence.plus.back().token == "$";
        const std::size_t body_end = tokens > 0 ? tokens - (wrapped_end ? 1 : 0) : 0;
        at.assign(tokens + 1, ids.size());
        for (std::size_t t = 1; t < body_end; ++t) {
            at[t] = ids.size();
            const japanese::PlusToken& token = sentence.plus[t];
            if (const auto* list = ids_of(token.symbol); list != nullptr) {
                add(*list, token.a1, token.a2, token.a3);
                if (token.token != "_")
                    add(pad, 0, 0, 0); // the pause is the pad itself
            }
        }
        for (std::size_t t = std::max<std::size_t>(body_end, 1); t <= tokens; ++t)
            at[t] = ids.size();
        add(or_nothing("$"), 0, 0, 0);
        for (std::size_t p = 0; p < sentence.phones.size(); ++p) {
            const japanese::Span s = sentence.phones[p].plus;
            if (s.end <= tokens && s.begin < s.end)
                out.phones.emplace_back(at[s.begin], at[s.end]);
            else
                out.phones.emplace_back(0, 0);
        }
        return out;
    }

    // Upstream Piper: ^ _ (phoneme _)... $, a phoneme a code point.
    begin_ids(config, ids);
    at.assign(sentence.piper.size() + 1, 0);
    for (std::size_t i = 0; i < sentence.piper.size(); ++i)
        at[i] = append_ids(config, sentence.piper[i], ids);
    at[sentence.piper.size()] = ids.size();
    end_ids(config, ids);
    for (const japanese::Phone& phone : sentence.phones) {
        const japanese::Span s = phone.piper;
        if (s.end <= sentence.piper.size() && s.begin < s.end)
            out.phones.emplace_back(at[s.begin], at[s.end]);
        else
            out.phones.emplace_back(0, 0);
    }
    return out;
}

namespace {

// A vowel phone of OpenJTalk's, devoiced ("U") or not, in lower case; 0 for
// any other phone.
char vowel_of(std::string_view phone) noexcept
{
    if (phone.size() != 1)
        return 0;
    const char c = phone[0] >= 'A' && phone[0] <= 'Z' ? static_cast<char>(phone[0] - 'A' + 'a') : phone[0];
    return std::string_view("aiueo").find(c) != std::string_view::npos ? c : 0;
}

bool is_kana(char32_t c) noexcept
{
    return (c >= 0x3041 && c <= 0x309F) || (c >= 0x30A0 && c <= 0x30FF);
}

// The vowel a kana ends in (あ to ん: a, i, u, e, o; ー and the rest 0), by
// its row in the hiragana block (katakana is the same, 0x60 on).
char kana_vowel(char32_t c) noexcept
{
    if (c >= 0x30A1 && c <= 0x30F6)
        c = static_cast<char32_t>(c - 0x60);
    const auto in = [c](std::u32string_view row) { return row.find(c) != std::u32string_view::npos; };
    if (in(U"ぁあかがさざただなはばぱまゃやらゎわ"))
        return 'a';
    if (in(U"ぃいきぎしじちぢにひびぴみりゐ"))
        return 'i';
    if (in(U"ぅうくぐすずっつづぬふぶぷむゅゆるゔ"))
        return 'u';
    if (in(U"ぇえけげせぜてでねへべぺめれゑ"))
        return 'e';
    if (in(U"ぉおこごそぞとどのほぼぽもょよろを"))
        return 'o';
    return 0;
}

} // namespace

std::vector<std::string> mora_spellings(const std::string& written, const std::vector<std::string>& morae)
{
    std::vector<std::string> out(morae.size());
    if (out.empty())
        return out;
    const auto points = decode_utf8(written);
    std::size_t needed = 0;
    for (const std::string& kana : morae)
        if (const auto p = decode_utf8(kana))
            needed += p->size();
    const bool all_kana = points && points->size() == needed &&
                          std::ranges::all_of(*points, [](const CodePoint& c) { return is_kana(c.value); });
    if (!all_kana) {
        out[0] = written;
        return out;
    }
    std::size_t at = 0;
    for (std::size_t m = 0; m < morae.size(); ++m) {
        const auto p = decode_utf8(morae[m]);
        const std::size_t n = p ? p->size() : 0;
        if (n > 0) {
            const std::size_t begin = (*points)[at].begin;
            const std::size_t end = (*points)[at + n - 1].end;
            out[m] = written.substr(begin, end - begin);
        }
        at += n;
    }
    return out;
}

std::vector<japanese::Span> japanese_syllables(const japanese::Sentence& sentence)
{
    std::vector<japanese::Span> out;
    const auto& morae = sentence.morae;
    const auto& phones = sentence.phones;
    const auto has_phones = [&](const japanese::Mora& m) {
        return m.phones.end > m.phones.begin && m.phones.end <= phones.size();
    };
    // A mora's only phone, or "" when it has none or several.
    const auto only = [&](const japanese::Mora& m) -> std::string_view {
        return has_phones(m) && m.phones.end == m.phones.begin + 1 ? std::string_view(phones[m.phones.begin].phone)
                                                                   : std::string_view();
    };
    const auto last = [&](const japanese::Mora& m) -> std::string_view {
        return has_phones(m) ? std::string_view(phones[m.phones.end - 1].phone) : std::string_view();
    };
    const auto first = [&](const japanese::Mora& m) -> std::string_view {
        return has_phones(m) ? std::string_view(phones[m.phones.begin].phone) : std::string_view();
    };
    // What CLASSIC reads for each mora: a word written in kana as written, a
    // word with kanji as OpenJTalk's reading of it (long vowels as ー), a kana
    // a mora, in order. A mora past the end has none (a long vowel NJD took
    // from the word after, as でしょ+う, 書こ+う: written う, said apart).
    std::vector<std::u32string> seen(morae.size());
    for (std::size_t w = 0; w < sentence.words.size(); ++w) {
        const japanese::Word& word = sentence.words[w];
        const auto written = decode_utf8(word.text);
        const bool kana = written && !written->empty() &&
                          std::ranges::all_of(*written, [](const CodePoint& c) { return is_kana(c.value); });
        const auto source = kana ? written : decode_utf8(word.reading);
        if (!source)
            continue;
        std::size_t at = 0;
        for (std::size_t k = 0; k < morae.size(); ++k) {
            if (morae[k].word != w)
                continue;
            const auto mora = decode_utf8(morae[k].kana);
            const std::size_t n = mora ? mora->size() : 0;
            if (at + n > source->size()) {
                at = source->size();
                continue;
            }
            for (std::size_t i = at; i < at + n; ++i)
                seen[k] += (*source)[i].value;
            at += n;
        }
    }
    // Whether two morae, one after the other, are said in one go, as eSpeak
    // reads a word: no pause between them, and in one word or in words
    // written with nothing between them.
    const auto together = [&](std::size_t a, std::size_t b) {
        const japanese::Mora& x = morae[a];
        const japanese::Mora& y = morae[b];
        if (!has_phones(x) || !has_phones(y) || y.phones.begin != x.phones.end)
            return false; // a pause between them
        if (x.word == y.word || x.word >= sentence.words.size() || y.word >= sentence.words.size())
            return true;
        const japanese::Span u = sentence.words[x.word].bytes;
        const japanese::Span v = sentence.words[y.word].bytes;
        return u.empty() || v.empty() || u.end == v.begin;
    };
    for (std::size_t k = 0; k < morae.size(); ++k) {
        const japanese::Mora& m = morae[k];
        bool joins = false;
        if (k > 0 && !out.empty() && together(k - 1, k)) {
            const japanese::Mora& before = morae[k - 1];
            const std::string_view phone = only(m);
            if (phone == "cl") {
                joins = true;
            } else if (phone == "N") {
                // eSpeak's ん: a consonant before these and at a word's end
                // (part of the syllable), else a nasal vowel (a syllable).
                const std::string_view next = k + 1 < morae.size() && together(k, k + 1) ? first(morae[k + 1]) : "";
                joins = next.empty() || next == "N" || std::string_view("kgnmtdrc").find(next[0]) != std::string_view::npos;
            } else if (const char vowel = vowel_of(phone); vowel != 0 && vowel == vowel_of(last(before)) && m.word == before.word) {
                // A long vowel where CLASSIC reads one: ー, or the same vowel
                // again (おお, ねえ), not おう or えい.
                joins = seen[k] == U"ー" || (seen[k].size() == 1 && kana_vowel(seen[k][0]) == vowel);
            }
        }
        if (joins)
            out.back().end = k + 1;
        else
            out.push_back({k, k + 1});
    }
    return out;
}

PlusIds plus_ids(const VoiceConfig& config, const plus::Tokens& tokens)
{
    PlusIds out;
    static const std::vector<std::int64_t> nothing;
    const auto ids_of = [&](char32_t symbol) -> const std::vector<std::int64_t>& {
        const auto found = config.phoneme_ids.find(symbol);
        return found != config.phoneme_ids.end() ? found->second : nothing;
    };
    const auto& pad = ids_of(U'_');
    const auto add = [&](const std::vector<std::int64_t>& list, std::int64_t a1, std::int64_t a2, std::int64_t a3) {
        out.ids.insert(out.ids.end(), list.begin(), list.end());
        for (std::size_t i = 0; i < list.size(); ++i)
            out.prosody.insert(out.prosody.end(), {a1, a2, a3});
    };
    add(ids_of(U'^'), 0, 0, 0);
    if (!pad.empty())
        add({pad.front()}, 0, 0, 0);
    for (std::size_t t = 0; t < tokens.phonemes.size(); ++t) {
        const std::size_t begin = out.ids.size();
        const auto& list = ids_of(tokens.phonemes[t]);
        const std::size_t p = 3 * t;
        const bool features = p + 2 < tokens.prosody.size();
        for (const std::int64_t id : list) {
            add({id}, features ? tokens.prosody[p] : 0, features ? tokens.prosody[p + 1] : 0,
                features ? tokens.prosody[p + 2] : 0);
            if (std::ranges::find(pad, id) == pad.end())
                add(pad, 0, 0, 0);
        }
        out.tokens.emplace_back(begin, out.ids.size());
    }
    add(ids_of(U'$'), 0, 0, 0);
    return out;
}

namespace {

// Protobuf's wire format, as much as finding a message's field needs.
bool read_varint(std::string_view data, std::size_t& at, std::uint64_t& value)
{
    value = 0;
    for (int shift = 0; shift < 64 && at < data.size(); shift += 7) {
        const auto byte = static_cast<unsigned char>(data[at++]);
        value |= static_cast<std::uint64_t>(byte & 0x7F) << shift;
        if ((byte & 0x80) == 0)
            return true;
    }
    return false;
}

void write_varint(std::uint64_t value, std::string& out)
{
    while (value >= 0x80) {
        out += static_cast<char>((value & 0x7F) | 0x80);
        value >>= 7;
    }
    out += static_cast<char>(value);
}

// The first field `number` of a message, length-delimited: where its tag
// starts, where its contents start, and their length.
struct Field {
    std::size_t tag = 0;
    std::size_t begin = 0;
    std::size_t length = 0;
};
std::optional<Field> find_field(std::string_view message, std::uint64_t number)
{
    std::size_t at = 0;
    while (at < message.size()) {
        const std::size_t tag_at = at;
        std::uint64_t key = 0;
        if (!read_varint(message, at, key))
            return std::nullopt;
        std::uint64_t n = 0;
        switch (key & 7) {
        case 0:
            if (!read_varint(message, at, n))
                return std::nullopt;
            break;
        case 1: at += 8; break;
        case 5: at += 4; break;
        case 2:
            if (!read_varint(message, at, n) || n > message.size() - std::min(at, message.size()))
                return std::nullopt;
            if ((key >> 3) == number)
                return Field{tag_at, at, static_cast<std::size_t>(n)};
            at += static_cast<std::size_t>(n);
            break;
        default: return std::nullopt;
        }
        if (at > message.size())
            return std::nullopt;
    }
    return std::nullopt;
}

} // namespace

std::optional<std::string> with_output(std::string model, std::string_view tensor)
{
    // A node's output of that name: its bytes are in the graph.
    std::string named;
    write_varint(tensor.size(), named);
    named += tensor;
    if (model.find(named) == std::string::npos)
        return std::nullopt;
    constexpr std::uint64_t model_graph = 7;   // ModelProto.graph
    constexpr std::uint64_t graph_output = 12; // GraphProto.output
    const auto graph = find_field(model, model_graph);
    if (!graph)
        return std::nullopt;
    // ValueInfoProto { name: 1, type: 2 { tensor_type: 1 { elem_type: 1 = FLOAT } } }
    std::string value;
    value += '\x0A';
    value += named;
    value += "\x12\x04\x0A\x02\x08\x01";
    std::string output;
    write_varint((graph_output << 3) | 2, output);
    write_varint(value.size(), output);
    output += value;

    std::string patched;
    patched.reserve(model.size() + output.size() + 16);
    patched.append(model, 0, graph->tag);
    write_varint((model_graph << 3) | 2, patched);
    write_varint(graph->length + output.size(), patched);
    patched.append(model, graph->begin, graph->length);
    patched += output;
    patched.append(model, graph->begin + graph->length);
    return patched;
}

} // namespace pun::speech::neural
