// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// NEURAL voices (issue #348, ADR 0374, 0412): the installed voices, and a
// text spoken by one, with the syllable marks of the CLASSIC speech carried
// onto it.

#include "neural.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <tuple>
#include <utility>

namespace pun::speech {

namespace {

std::mutex folder_mutex;
std::filesystem::path voice_folder; // under folder_mutex

std::filesystem::path from_utf8(const std::string& text)
{
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

std::string to_utf8(const std::filesystem::path& path)
{
    const std::u8string s = path.u8string();
    return std::string(s.begin(), s.end());
}

constexpr std::string_view neural_prefix = "neural/";

std::optional<std::string> read_small_file(const std::filesystem::path& file)
{
    std::error_code e;
    const auto size = std::filesystem::file_size(file, e);
    if (e || size > 4u * 1024u * 1024u)
        return std::nullopt;
    std::ifstream in(file, std::ios::binary);
    if (!in)
        return std::nullopt;
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string title(std::string_view word) // "lessac" -> "Lessac", "_" a space
{
    std::string out(word);
    bool start = true;
    for (char& c : out) {
        if (c == '_' || c == '-')
            c = ' ';
        if (start && c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 32);
        start = c == ' ';
    }
    return out;
}

// The licence status and id in `<model>.licence` beside a model (issue #392,
// ADR 0415): its first two lines, trimmed; each "" when missing, too long or
// not plain ASCII; both "" when there is no such file.
std::pair<std::string, std::string> licence_beside(const std::filesystem::path& model)
{
    std::filesystem::path file = model;
    file += ".licence";
    std::error_code e;
    if (!std::filesystem::is_regular_file(file, e) || std::filesystem::file_size(file, e) > 1024 || e)
        return {};
    const auto text = read_small_file(file);
    if (!text)
        return {};
    std::string_view rest = *text;
    const auto next_line = [&rest]() {
        const std::size_t end = std::min(rest.find('\n'), rest.size());
        std::string_view line = rest.substr(0, end);
        rest.remove_prefix(std::min(end + 1, rest.size()));
        while (!line.empty() && (line.front() == ' ' || line.front() == '\t'))
            line.remove_prefix(1);
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t' || line.back() == '\r'))
            line.remove_suffix(1);
        const bool plain = line.size() <= 64 && std::ranges::none_of(line, [](char c) { return c < 0x20 || c > 0x7e; });
        return plain ? std::string(line) : std::string();
    };
    std::string status = next_line();
    std::string licence = next_line();
    return {std::move(status), std::move(licence)};
}

// One model's voices: one, or one per speaker.
void add_model(const std::filesystem::path& model, std::vector<neural::InstalledVoice>& out)
{
    std::filesystem::path config_file = model;
    config_file += ".json";
    const auto json = read_small_file(config_file);
    if (!json)
        return;
    auto config = neural::read_config(*json);
    if (!config)
        return;
    const std::string stem = to_utf8(model.stem()); // en_US-lessac-medium
    const std::string name = title(config->dataset.empty() ? stem : config->dataset);
    // Its language as languages() has it: Piper's "en" (ljspeech, norman) is
    // eSpeak NG's "en-gb", as eSpeak NG gives Piper (issue #392).
    std::string language = language_id(config->espeak_voice);
    if (language.empty())
        language = config->espeak_voice;
    std::ranges::transform(language, language.begin(),
                           [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
    neural::InstalledVoice v;
    v.voice.kind = VoiceKind::neural;
    v.voice.language = language;
    std::tie(v.voice.licence_status, v.voice.licence) = licence_beside(model);
    v.model = model;
    v.config_file = config_file;
    if (config->speakers > 1 && !config->speaker_ids.empty()) {
        for (const auto& [speaker, id] : config->speaker_ids) {
            neural::InstalledVoice one = v;
            one.voice.id = std::string(neural_prefix) + stem + "/" + speaker;
            one.voice.name = name + " " + title(speaker);
            one.speaker = id;
            one.config = *config;
            out.push_back(std::move(one));
        }
        return;
    }
    v.voice.id = std::string(neural_prefix) + stem;
    v.voice.name = name;
    v.config = std::move(*config);
    out.push_back(std::move(v));
}

// The cached model: one voice's, kept until another's is asked for.
std::mutex model_mutex;
std::filesystem::path model_file;            // under model_mutex
std::unique_ptr<neural::Model> model_loaded; // under model_mutex

Result failure(Error error, std::string message)
{
    Result result;
    result.error = error;
    result.message = std::move(message);
    return result;
}

// A run of words spoken by one call of the model: a sentence, or a part of a
// long one. Its ids, and where each phoneme's are.
struct ChunkPhoneme {
    std::size_t from_start = 0; // in the CLASSIC audio
    std::size_t from_end = 0;
    std::size_t id_begin = 0;   // its ids and the pads after them
    std::size_t id_end = 0;
};
struct Chunk {
    std::size_t first_word = 0;
    std::size_t end_word = 0;
    std::size_t first_syllable = 0;
    std::size_t end_syllable = 0;
    std::vector<std::int64_t> ids;
    std::vector<ChunkPhoneme> phonemes;
};

constexpr std::size_t max_chunk_words = 40;

bool is_one_of(char c, std::string_view set)
{
    return set.find(c) != std::string_view::npos;
}

// The punctuation Piper puts after a word (one mark, as its phonemizer does
// for a clause's end), and whether a sentence ends there.
std::pair<char, bool> punctuation_after(std::string_view gap)
{
    for (char c : gap)
        if (is_one_of(c, ".!?"))
            return {c, true};
    for (char c : gap)
        if (is_one_of(c, ",;:"))
            return {c, false};
    return {0, false};
}

std::vector<Chunk> chunks_of(const Request& request, const Speech& speech,
                             const std::vector<std::vector<PiperPhoneme>>& phonemes, const neural::VoiceConfig& config)
{
    // The words' punctuation, and the runs of words.
    std::vector<char> marks(speech.words.size(), 0);
    std::vector<Chunk> runs;
    Chunk open;
    for (std::size_t w = 0; w < speech.words.size(); ++w) {
        const std::size_t gap_end = w + 1 < speech.words.size() ? speech.words[w + 1].begin : request.text.size();
        const std::size_t gap_begin = std::min(speech.words[w].end, gap_end);
        const auto [mark, sentence] =
            punctuation_after(std::string_view(request.text).substr(gap_begin, gap_end - gap_begin));
        marks[w] = mark;
        if (sentence || w + 1 == speech.words.size() || w + 1 - open.first_word >= max_chunk_words) {
            open.end_word = w + 1;
            runs.push_back(open);
            open = Chunk{};
            open.first_word = w + 1;
        }
    }
    // Each run's syllables; one without any joins a neighbour.
    std::vector<Chunk> chunks;
    std::size_t s = 0;
    for (Chunk& c : runs) {
        c.first_syllable = s;
        while (s < speech.syllables.size() && speech.syllables[s].word < c.end_word)
            ++s;
        c.end_syllable = s;
        if (!chunks.empty() && (c.end_syllable == c.first_syllable || chunks.back().end_syllable == chunks.back().first_syllable)) {
            chunks.back().end_word = c.end_word;
            chunks.back().end_syllable = c.end_syllable;
            continue;
        }
        chunks.push_back(c);
    }
    std::erase_if(chunks, [](const Chunk& c) { return c.end_syllable == c.first_syllable; });
    // Their ids: word, punctuation, a space between words.
    for (Chunk& c : chunks) {
        neural::begin_ids(config, c.ids);
        for (std::size_t w = c.first_word; w < c.end_word; ++w) {
            if (w < phonemes.size())
                for (const PiperPhoneme& p : phonemes[w]) {
                    ChunkPhoneme cp;
                    cp.from_start = p.start;
                    cp.from_end = p.end;
                    cp.id_begin = neural::append_ids(config, p.text, c.ids);
                    cp.id_end = c.ids.size();
                    c.phonemes.push_back(cp);
                }
            if (marks[w] != 0)
                neural::append_ids(config, std::string(1, marks[w]), c.ids);
            if (w + 1 < c.end_word)
                neural::append_ids(config, " ", c.ids);
        }
        neural::end_ids(config, c.ids);
    }
    return chunks;
}

// The places of a chunk's phonemes in the model's audio, from its durations:
// for each phoneme, where its first id starts and its last pad ends. Empty
// when the durations don't fit the audio.
std::vector<std::pair<double, double>> places(const Chunk& chunk, const neural::Spoken& spoken)
{
    if (spoken.frames.size() != chunk.ids.size())
        return {};
    std::vector<double> at(chunk.ids.size() + 1, 0.0);
    for (std::size_t i = 0; i < chunk.ids.size(); ++i)
        at[i + 1] = at[i] + std::max(0.0f, spoken.frames[i]);
    if (at.back() <= 0.0)
        return {};
    // The decoder makes the same number of samples for each frame (256).
    const double hop = static_cast<double>(spoken.audio.size()) / at.back();
    if (hop < 64.0 || hop > 2048.0 || std::abs(hop - std::round(hop)) > 0.01)
        return {};
    std::vector<std::pair<double, double>> out;
    for (const ChunkPhoneme& p : chunk.phonemes)
        out.emplace_back(at[p.id_begin] * hop, at[p.id_end] * hop);
    return out;
}

std::pair<std::size_t, std::size_t> sounding(const std::vector<float>& audio, double rate)
{
    const auto hop = std::max<std::size_t>(1, static_cast<std::size_t>(rate * 0.01));
    std::vector<double> levels;
    for (std::size_t at = 0; at < audio.size(); at += hop) {
        double sum = 0.0;
        const std::size_t end = std::min(audio.size(), at + hop);
        for (std::size_t i = at; i < end; ++i)
            sum += static_cast<double>(audio[i]) * audio[i];
        levels.push_back(std::sqrt(sum / static_cast<double>(end - at)));
    }
    const double loudest = levels.empty() ? 0.0 : *std::ranges::max_element(levels);
    if (loudest <= 0.0)
        return {0, audio.size()};
    std::size_t first = 0;
    while (first < levels.size() && levels[first] < loudest * 0.01)
        ++first;
    std::size_t last = levels.size();
    while (last > first && levels[last - 1] < loudest * 0.01)
        --last;
    const std::size_t begin = first > 0 ? (first - 1) * hop : 0;
    const std::size_t end = std::min(audio.size(), (last + 1) * hop);
    return {begin, std::max(end, begin + 1)};
}

double rms(std::span<const float> audio)
{
    double sum = 0.0;
    for (float x : audio)
        sum += static_cast<double>(x) * x;
    return audio.empty() ? 0.0 : std::sqrt(sum / static_cast<double>(audio.size()));
}

} // namespace

bool is_neural_voice(const std::string& id) noexcept
{
    return std::string_view(id).starts_with(neural_prefix);
}

void set_neural_voice_folder(const std::string& folder)
{
    const std::lock_guard lock(folder_mutex);
    voice_folder = from_utf8(folder);
}

std::vector<Voice> neural_voices()
{
    std::vector<Voice> list;
    if (!neural_runtime_loaded())
        return list;
    std::filesystem::path folder;
    {
        const std::lock_guard lock(folder_mutex);
        folder = voice_folder;
    }
    for (auto& v : neural::find_voices(folder))
        list.push_back(std::move(v.voice));
    return list;
}

namespace neural {

std::vector<InstalledVoice> find_voices(const std::filesystem::path& folder)
{
    std::vector<InstalledVoice> found;
    if (folder.empty())
        return found;
    const auto models_in = [&](const std::filesystem::path& dir, bool deeper) {
        std::error_code e;
        std::vector<std::filesystem::path> models;
        std::vector<std::filesystem::path> folders;
        for (std::filesystem::directory_iterator it(dir, e), end; !e && it != end; it.increment(e)) {
            const auto& path = it->path();
            std::error_code f;
            if (it->is_directory(f)) {
                folders.push_back(path);
            } else if (path.extension() == ".onnx") {
                models.push_back(path);
            }
        }
        std::ranges::sort(models);
        std::ranges::sort(folders);
        for (const auto& model : models)
            add_model(model, found);
        return deeper ? folders : std::vector<std::filesystem::path>();
    };
    try {
        for (const auto& inner : models_in(folder, true))
            models_in(inner, false);
    } catch (...) { // out of memory, a name that doesn't convert: what was found
    }
    // By name; the same name twice (one dataset in two qualities) says which.
    std::ranges::stable_sort(found, {}, [](const InstalledVoice& v) { return v.voice.name; });
    for (std::size_t i = 0; i < found.size(); ++i) {
        const bool twin = (i > 0 && found[i - 1].voice.name == found[i].voice.name)
                       || (i + 1 < found.size() && found[i + 1].voice.name == found[i].voice.name);
        if (twin && !found[i].config.quality.empty())
            found[i].voice.name += " (" + found[i].config.quality + ")";
    }
    // Two copies of one file name: the first found.
    std::vector<InstalledVoice> unique;
    for (auto& v : found)
        if (std::ranges::none_of(unique, [&](const InstalledVoice& u) { return u.voice.id == v.voice.id; }))
            unique.push_back(std::move(v));
    return unique;
}

} // namespace neural

Result speak_neural(const Request& request, std::vector<Syllable>* aligned)
{
    std::filesystem::path folder;
    {
        const std::lock_guard lock(folder_mutex);
        folder = voice_folder;
    }
    if (!neural_runtime_loaded())
        return failure(Error::unknown_voice, "no voice \"" + request.voice + "\": NEURAL voices need ONNX Runtime");
    const auto voices = neural::find_voices(folder);
    const auto voice = std::ranges::find_if(voices, [&](const neural::InstalledVoice& v) { return v.voice.id == request.voice; });
    if (voice == voices.end())
        return failure(Error::unknown_voice, "no voice \"" + request.voice + "\": it isn't installed");
    const neural::VoiceConfig& config = voice->config;

    // The CLASSIC speech of the voice's language: the words, the syllables
    // and their times, and the phonemes.
    std::vector<std::vector<PiperPhoneme>> phonemes;
    Request classic = request;
    classic.language = voice->voice.language;
    classic.voice = plain_voice;
    Result spoken = speak_classic(classic, &phonemes);
    if (!spoken.ok()) {
        if (spoken.error == Error::unknown_language)
            spoken.message = "the voice speaks a language that isn't here (" + classic.language + ")";
        return spoken;
    }
    Result result;
    result.speech.sample_rate = config.sample_rate;
    if (spoken.speech.audio.empty())
        return result; // nothing to say

    const Speech& from = spoken.speech;
    const double from_rate = from.sample_rate;
    const double to_rate = config.sample_rate;
    const int words_per_minute = std::clamp(request.words_per_minute, min_words_per_minute, max_words_per_minute);
    const auto length_scale =
        static_cast<float>(config.length_scale * static_cast<double>(default_words_per_minute) / words_per_minute);

    std::vector<float> audio;
    std::vector<Syllable> syllables = from.syllables;
    if (aligned != nullptr)
        *aligned = from.syllables;
    std::size_t previous_end_from = 0; // the last chunk's sound's end, in each audio
    std::size_t previous_end_to = 0;
    const std::lock_guard lock(model_mutex);
    if (model_loaded == nullptr || model_file != voice->model) {
        model_loaded.reset();
        std::string error;
        model_loaded = neural::open_model(voice->model, &error);
        if (model_loaded == nullptr)
            return failure(Error::engine_failed, error);
        model_file = voice->model;
    }
    for (const Chunk& chunk : chunks_of(request, from, phonemes, config)) {
        std::string error;
        auto made = model_loaded->run(chunk.ids, static_cast<float>(config.noise_scale), length_scale,
                                      static_cast<float>(config.noise_w), voice->speaker, &error);
        if (!made)
            return failure(Error::engine_failed, error);
        const auto [begin, end] = sounding(made->audio, to_rate);

        // Its syllables' part of the CLASSIC audio.
        const std::size_t from_begin = from.syllables[chunk.first_syllable].start;
        const std::size_t from_end = std::max(from_begin + 1, from.syllables[chunk.end_syllable - 1].end);
        // The pause before it as CLASSIC has it; the model's own silence counts.
        std::size_t at = audio.size();
        if (!audio.empty()) {
            const double pause = static_cast<double>(from_begin - std::min(from_begin, previous_end_from)) / from_rate;
            const auto wanted = static_cast<std::size_t>(pause * to_rate);
            at = std::max(audio.size(), previous_end_to + wanted >= begin ? previous_end_to + wanted - begin : 0);
        }
        audio.resize(at, 0.0f);
        audio.insert(audio.end(), made->audio.begin(), made->audio.end());

        // The marks: where the model put each phoneme, when it says; else
        // the CLASSIC audio aligned to its own.
        const auto placed = places(chunk, *made);
        const neural::TimeMap map =
            placed.empty() || aligned != nullptr
                ? neural::align(std::span(from.audio).subspan(from_begin, from_end - from_begin), from_rate,
                                std::span(made->audio).subspan(begin, end - begin), to_rate)
                : neural::TimeMap();
        const auto by_alignment = [&](std::size_t sample) {
            const double seconds = static_cast<double>(sample - std::min(sample, from_begin)) / from_rate;
            return at + begin + static_cast<std::size_t>(std::lround(map(seconds) * to_rate));
        };
        // A mark is a phoneme's start or end in the CLASSIC audio; one that
        // has some length first (those too short for a sample share it).
        const auto by_duration = [&](std::size_t sample, bool start) {
            std::optional<double> found;
            for (std::size_t i = 0; i < chunk.phonemes.size(); ++i) {
                const ChunkPhoneme& p = chunk.phonemes[i];
                if ((start ? p.from_start : p.from_end) != sample)
                    continue;
                const double to = start ? placed[i].first : placed[i].second;
                if (p.from_end > p.from_start)
                    return at + static_cast<std::size_t>(std::lround(to));
                if (!found)
                    found = to;
            }
            if (found)
                return at + static_cast<std::size_t>(std::lround(*found));
            return by_alignment(sample); // not a phoneme's: never so far
        };
        for (std::size_t s = chunk.first_syllable; s < chunk.end_syllable; ++s) {
            if (aligned != nullptr) {
                Syllable& y = (*aligned)[s];
                y.start = by_alignment(y.start);
                y.end = by_alignment(y.end);
                y.vowel_start = by_alignment(y.vowel_start);
                y.vowel_end = by_alignment(y.vowel_end);
            }
            Syllable& y = syllables[s];
            if (placed.empty()) {
                y.start = by_alignment(y.start);
                y.end = by_alignment(y.end);
                y.vowel_start = by_alignment(y.vowel_start);
                y.vowel_end = by_alignment(y.vowel_end);
            } else {
                y.start = by_duration(y.start, true);
                y.end = by_duration(y.end, false);
                y.vowel_start = by_duration(y.vowel_start, true);
                y.vowel_end = by_duration(y.vowel_end, false);
            }
        }
        previous_end_from = from_end;
        previous_end_to = at + end;
    }
    if (audio.empty())
        return result;

    // As loud as the CLASSIC speech, never clipping.
    const double level = rms(audio);
    double gain = level > 0.0 ? rms(from.audio) / level : 1.0;
    float peak = 0.0f;
    for (float x : audio)
        peak = std::max(peak, std::abs(x));
    if (peak > 0.0f)
        gain = std::min(gain, 0.95 / peak);
    for (float& x : audio)
        x = static_cast<float>(x * gain);

    // In order, apart, each with a vowel of at least a sample.
    const auto tidy = [&](std::vector<Syllable>& list) {
        const std::size_t length = audio.size();
        std::size_t floor = 0;
        for (Syllable& y : list) {
            y.start = std::min(std::max(y.start, floor), length - 1);
            y.end = std::clamp(y.end, y.start + 1, length);
            y.vowel_start = std::clamp(y.vowel_start, y.start, y.end - 1);
            y.vowel_end = std::clamp(y.vowel_end, y.vowel_start + 1, y.end);
            floor = y.end;
        }
    };
    tidy(syllables);
    if (aligned != nullptr)
        tidy(*aligned);
    result.speech.audio = std::move(audio);
    result.speech.words = from.words;
    result.speech.syllables = std::move(syllables);
    return result;
}

} // namespace pun::speech
