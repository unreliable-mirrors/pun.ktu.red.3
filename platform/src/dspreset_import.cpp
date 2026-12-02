// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/dspreset_import.hpp>

#include <pun/platform/sound_file.hpp>

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <locale>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace pun::platform {

namespace fs = std::filesystem;

namespace {

constexpr std::uintmax_t max_preset_bytes = 16u << 20; // a preset is text: 16 MB is far past any real one

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); });
    return s;
}

std::string trim(const std::string& s)
{
    const auto b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) {
        return {};
    }
    const auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

std::string utf8(const juce::String& s) { return s.toStdString(); }

// A path as UTF-8 (path::string() throws on names outside the code page).
std::string utf8(const fs::path& p) { return utf8(juce::String(p.wstring().c_str())); }

// A whole number or a decimal, nothing else around it.
std::optional<double> parse_number(const std::string& text)
{
    std::string t = trim(text);
    if (!t.empty() && t.front() == '+') {
        t.erase(0, 1);
    }
    if (t.empty()) {
        return std::nullopt;
    }
    double v = 0.0;
#if defined(_LIBCPP_VERSION)
    // libc++ (macOS, issue #268): no floating-point from_chars on the macOS
    // versions we run on. A stream in the classic locale reads the same
    // numbers; a sign or space it would take first is refused as from_chars
    // refuses it.
    if (t.front() == '+' || t.front() == ' ') {
        return std::nullopt;
    }
    std::istringstream in(t);
    in.imbue(std::locale::classic());
    in >> std::noskipws >> v;
    if (in.fail() || in.peek() != std::char_traits<char>::eof() || !std::isfinite(v)) {
        return std::nullopt;
    }
#else
    const char* end = t.data() + t.size();
    const auto [p, ec] = std::from_chars(t.data(), end, v);
    if (ec != std::errc{} || p != end || !std::isfinite(v)) {
        return std::nullopt;
    }
#endif
    return v;
}

// A MIDI note: a number or a name (C3 = 60; sharps '#', flats 'b').
std::optional<double> parse_note(const std::string& text)
{
    if (auto n = parse_number(text)) {
        return n;
    }
    const std::string t = trim(text);
    if (t.empty()) {
        return std::nullopt;
    }
    static constexpr int steps[7] = {9, 11, 0, 2, 4, 5, 7}; // a..g
    const char letter = static_cast<char>(t[0] >= 'A' && t[0] <= 'Z' ? t[0] - 'A' + 'a' : t[0]);
    if (letter < 'a' || letter > 'g') {
        return std::nullopt;
    }
    int semitone = steps[letter - 'a'];
    std::size_t at = 1;
    if (at < t.size() && t[at] == '#') {
        ++semitone;
        ++at;
    } else if (at < t.size() && (t[at] == 'b' || t[at] == 'B') && at + 1 < t.size()) {
        --semitone;
        ++at;
    }
    const auto octave = parse_number(t.substr(at));
    if (!octave || *octave != std::floor(*octave)) {
        return std::nullopt;
    }
    return (*octave + 2.0) * 12.0 + semitone;
}

// "-3dB" / "-3 db" (dB) or "0.5" (linear) -> dB.
std::optional<double> parse_volume_db(const std::string& text)
{
    std::string t = trim(text);
    const std::string l = lower(t);
    if (l.size() >= 2 && l.compare(l.size() - 2, 2, "db") == 0) {
        return parse_number(t.substr(0, t.size() - 2));
    }
    const auto v = parse_number(t);
    if (!v) {
        return std::nullopt;
    }
    if (*v <= 0.0) {
        return engine::KeymapZone::min_gain_db;
    }
    return 20.0 * std::log10(*v);
}

std::optional<bool> parse_bool(const std::string& text)
{
    const std::string t = lower(trim(text));
    if (t == "true" || t == "1" || t == "yes" || t == "on") {
        return true;
    }
    if (t == "false" || t == "0" || t == "no" || t == "off") {
        return false;
    }
    return std::nullopt;
}

std::int64_t to_frames(double v)
{
    constexpr double limit = 1e15;
    return static_cast<std::int64_t>(std::llround(std::clamp(v, -limit, limit)));
}

std::uint8_t to_midi(double v, int lo) { return static_cast<std::uint8_t>(std::clamp<long>(std::lround(std::clamp(v, -1e6, 1e6)), lo, 127)); }

// What wasn't mapped: each line once, with a count when it came up again.
class Report {
public:
    void add(const std::string& line)
    {
        for (auto& [text, count] : lines_) {
            if (text == line) {
                ++count;
                return;
            }
        }
        lines_.emplace_back(line, 1);
    }
    [[nodiscard]] std::vector<std::string> lines() const
    {
        std::vector<std::string> out;
        for (const auto& [text, count] : lines_) {
            out.push_back(count > 1 ? text + " (" + std::to_string(count) + ")" : text);
        }
        return out;
    }

private:
    std::vector<std::pair<std::string, int>> lines_;
};

// Attributes read; the rest of a <groups> / <group> / <sample>'s are reported.
bool mapped_attribute(const std::string& name)
{
    static const char* const known[] = {
        "path",      "rootnote",  "lonote",        "hinote",  "lovel",   "hivel",  "start",
        "end",       "loopstart", "loopend",       "loopenabled", "loopcrossfade", "volume", "pan",
        "tuning",    "attack",    "decay",         "sustain", "release", "seqmode", "seqposition",
        "seqlength", "trigger",   "enabled",       "name"};
    const std::string l = lower(name);
    return std::any_of(std::begin(known), std::end(known), [&](const char* k) { return l == k; });
}

// An attribute, case-insensitively (presets in the wild vary).
const juce::String* find_attribute(const juce::XmlElement* e, const char* name)
{
    if (e == nullptr) {
        return nullptr;
    }
    for (int i = 0; i < e->getNumAttributes(); ++i) {
        if (e->getAttributeName(i).equalsIgnoreCase(name)) {
            return &e->getAttributeValue(i);
        }
    }
    return nullptr;
}

// The three levels a sample's attributes come from, nearest first.
struct Levels {
    const juce::XmlElement* at[3] = {nullptr, nullptr, nullptr}; // sample, group, groups

    // The nearest level's value, and which level (0-2) it came from.
    [[nodiscard]] std::optional<std::pair<std::string, int>> get(const char* name) const
    {
        for (int i = 0; i < 3; ++i) {
            if (const juce::String* v = find_attribute(at[i], name)) {
                return std::make_pair(utf8(*v), i);
            }
        }
        return std::nullopt;
    }
};

struct Envelope {
    std::optional<double> attack, decay, sustain, release;
    [[nodiscard]] bool any() const { return attack || decay || sustain || release; }
    friend bool operator==(const Envelope&, const Envelope&) = default;
};

// A sample file, read once.
struct SampleFile {
    LoadedSound sound;
    double scale = 1.0;                                   // frames at the engine's rate per file frame
    std::optional<std::pair<std::int64_t, std::int64_t>> wav_loop; // the WAV's own loop, file frames, end inclusive
};

std::optional<std::pair<std::int64_t, std::int64_t>> read_wav_loop(const fs::path& path)
{
    const juce::File file(path.wstring().c_str());
    auto in = std::make_unique<juce::FileInputStream>(file);
    if (in->failedToOpen()) {
        return std::nullopt;
    }
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(in.release(), true));
    if (reader == nullptr) {
        return std::nullopt;
    }
    const auto& meta = reader->metadataValues;
    if (meta.getValue("NumSampleLoops", "0").getIntValue() < 1 || !meta.containsKey("Loop0Start") ||
        !meta.containsKey("Loop0End")) {
        return std::nullopt;
    }
    const auto s = meta.getValue("Loop0Start", "0").getLargeIntValue();
    const auto e = meta.getValue("Loop0End", "0").getLargeIntValue();
    if (s < 0 || e < s) {
        return std::nullopt;
    }
    return std::make_pair(static_cast<std::int64_t>(s), static_cast<std::int64_t>(e));
}

struct Zone {
    engine::KeymapZone zone;
    Envelope envelope;
    double seq_position = 0.0; // 0: not in a round robin
    std::string seq_scope;     // the element that set the round robin
};

class Parser {
public:
    Parser(fs::path folder, double engine_rate) : folder_(std::move(folder)), engine_rate_(engine_rate) {}

    void root(const juce::XmlElement& e)
    {
        int groups_index = 0; // <DecentSampler minVersion="..."> and the like: nothing to map
        for (const auto* child : e.getChildIterator()) {
            if (child->isTextElement()) {
                continue;
            }
            const std::string tag = utf8(child->getTagName());
            if (lower(tag) == "groups") {
                groups(*child, groups_index++);
            } else {
                report_.add("SKIPPED <" + tag + ">");
            }
        }
    }

    std::vector<Zone> zones;
    Report report_;
    std::map<std::string, int> ignored; // attribute -> times
    std::map<std::string, SampleFile> files;

private:
    void attributes(const juce::XmlElement& e)
    {
        for (int i = 0; i < e.getNumAttributes(); ++i) {
            const std::string n = utf8(e.getAttributeName(i));
            if (!mapped_attribute(n)) {
                ++ignored[n];
            }
        }
    }

    void groups(const juce::XmlElement& e, int index)
    {
        attributes(e);
        int group_index = 0;
        for (const auto* child : e.getChildIterator()) {
            if (child->isTextElement()) {
                continue;
            }
            const std::string tag = utf8(child->getTagName());
            if (lower(tag) == "group") {
                group(*child, e, index, group_index++);
            } else {
                report_.add("SKIPPED <" + tag + "> IN <groups>");
            }
        }
    }

    void group(const juce::XmlElement& g, const juce::XmlElement& gs, int groups_index, int group_index)
    {
        attributes(g);
        if (const juce::String* en = find_attribute(&g, "enabled")) {
            if (parse_bool(utf8(*en)) == false) {
                report_.add("SKIPPED A DISABLED <group>");
                return;
            }
        }
        for (const auto* child : g.getChildIterator()) {
            if (child->isTextElement()) {
                continue;
            }
            const std::string tag = utf8(child->getTagName());
            if (lower(tag) == "sample") {
                attributes(*child);
                Levels lv;
                lv.at[0] = child;
                lv.at[1] = &g;
                lv.at[2] = &gs;
                sample(lv, groups_index, group_index);
            } else {
                report_.add("SKIPPED <" + tag + "> IN A <group>");
            }
        }
    }

    // A value read as a number (note names too for notes); a bad one is
    // reported and reads as none.
    std::optional<double> number(const Levels& lv, const char* name, bool note = false)
    {
        const auto v = lv.get(name);
        if (!v) {
            return std::nullopt;
        }
        const auto n = note ? parse_note(v->first) : parse_number(v->first);
        if (!n) {
            report_.add(std::string("BAD VALUE: ") + name + "=\"" + v->first + "\"");
        }
        return n;
    }

    // Each level's own value, summed (volume in dB, tuning).
    double summed(const Levels& lv, const char* name, bool volume)
    {
        double sum = 0.0;
        for (const juce::XmlElement* e : lv.at) {
            if (const juce::String* v = find_attribute(e, name)) {
                const std::string text = utf8(*v);
                const auto n = volume ? parse_volume_db(text) : parse_number(text);
                if (n) {
                    sum += *n;
                } else {
                    report_.add(std::string("BAD VALUE: ") + name + "=\"" + text + "\"");
                }
            }
        }
        return sum;
    }

    SampleFile* load(const std::string& path_text)
    {
        std::string t = path_text;
        std::replace(t.begin(), t.end(), '\\', '/');
        fs::path p(juce::String::fromUTF8(t.c_str()).toWideCharPointer());
        if (p.is_relative()) {
            p = folder_ / p;
        }
        p = p.lexically_normal();
        const std::string key = utf8(p);
        auto it = files.find(key);
        if (it == files.end()) {
            SampleFile f;
            std::error_code ec;
            if (!fs::is_regular_file(p, ec)) {
                f.sound.error = "MISSING SAMPLE: " + t;
            } else {
                f.sound = load_sample_file(p, engine_rate_);
                if (f.sound.ok && f.sound.original != nullptr && f.sound.original->frames() > 0) {
                    f.scale = static_cast<double>(f.sound.sound->frames()) /
                              static_cast<double>(f.sound.original->frames());
                    if (f.sound.format == "WAV") {
                        f.wav_loop = read_wav_loop(p);
                    }
                } else if (f.sound.ok) {
                    f.sound.ok = false;
                    f.sound.error = "EMPTY SAMPLE: " + t;
                }
            }
            if (!f.sound.ok) {
                report_.add(f.sound.error.empty() ? "CANNOT READ SAMPLE: " + t : f.sound.error);
            }
            it = files.emplace(key, std::move(f)).first;
        }
        return it->second.sound.ok ? &it->second : nullptr;
    }

    void sample(const Levels& lv, int groups_index, int group_index)
    {
        if (const auto trig = lv.get("trigger")) {
            const std::string t = lower(trim(trig->first));
            if (t == "release") {
                report_.add("SKIPPED RELEASE-TRIGGERED SAMPLES");
                return;
            }
            if (t == "first" || t == "legato") {
                report_.add("PLAYED AS trigger=\"attack\": trigger=\"" + t + "\"");
            } else if (!t.empty() && t != "attack") {
                report_.add("BAD VALUE: trigger=\"" + trig->first + "\"");
            }
        }
        const auto path = lv.get("path");
        if (!path || trim(path->first).empty()) {
            report_.add("SKIPPED A <sample> WITHOUT A path");
            return;
        }
        SampleFile* file = load(trim(path->first));
        if (file == nullptr) {
            return;
        }

        Zone z;
        engine::KeymapZone& k = z.zone;
        k.sample = file->sound.sound;
        const double scale = file->scale;
        const auto frames = [&](double f) { return to_frames(f * scale); };

        k.key_lo = to_midi(number(lv, "loNote", true).value_or(0.0), 0);
        k.key_hi = to_midi(number(lv, "hiNote", true).value_or(127.0), 0);
        k.vel_lo = to_midi(number(lv, "loVel").value_or(1.0), 1);
        k.vel_hi = to_midi(number(lv, "hiVel").value_or(127.0), 1);

        // Tuning: whole semitones move the root (up a semitone plays the root
        // a semitone lower), the rest is the fine tune.
        const double root = std::clamp(number(lv, "rootNote", true).value_or(60.0), -1e6, 1e6);
        const double tuning = std::clamp(summed(lv, "tuning", false), -1e6, 1e6);
        const double whole = std::round(tuning);
        const double shifted = std::round(root) - whole;
        if (shifted < 0.0 || shifted > 127.0) {
            report_.add("ROOT OUT OF RANGE (rootNote AND tuning): CLAMPED TO 0-127");
        }
        k.root_key = to_midi(shifted, 0);
        k.fine_tune_cents = (tuning - whole) * 100.0;

        const auto start = number(lv, "start");
        const auto end = number(lv, "end");
        k.start = start ? std::max<std::int64_t>(0, frames(*start)) : 0;
        k.end = end ? std::max<std::int64_t>(0, frames(*end + 1.0)) : -1; // `end` is the last frame played

        const auto loop_on = lv.get("loopEnabled");
        bool looped = false;
        if (loop_on) {
            const auto b = parse_bool(loop_on->first);
            if (!b) {
                report_.add("BAD VALUE: loopEnabled=\"" + loop_on->first + "\"");
            }
            looped = b.value_or(false);
        }
        if (looped) {
            k.loop.on = true;
            const auto ls = number(lv, "loopStart");
            const auto le = number(lv, "loopEnd");
            if (ls || le) {
                k.loop.start = ls ? std::max<std::int64_t>(0, frames(*ls)) : k.start;
                k.loop.end = le ? std::max<std::int64_t>(0, frames(*le + 1.0)) : -1;
            } else if (file->wav_loop) {
                k.loop.start = frames(static_cast<double>(file->wav_loop->first));
                k.loop.end = frames(static_cast<double>(file->wav_loop->second) + 1.0);
            } else {
                k.loop.start = k.start;
                k.loop.end = -1;
                report_.add("NO LOOP POINTS: " + trim(path->first) + " LOOPS ALL OF S..E");
            }
            if (const auto xf = number(lv, "loopCrossfade")) {
                const double rate = file->sound.file_rate > 0.0 ? file->sound.file_rate : 48000.0;
                k.loop.crossfade_ms = std::clamp(*xf / rate * 1000.0, 0.0, engine::ZoneLoop::max_crossfade_ms);
            }
        }

        const double gain = summed(lv, "volume", true);
        if (gain > engine::KeymapZone::max_gain_db) {
            report_.add("VOLUME OVER +24 dB: CLAMPED");
        }
        k.gain_db = gain;
        if (const auto pan = number(lv, "pan")) {
            k.pan = std::clamp(*pan / 100.0, -1.0, 1.0);
        }

        z.envelope.attack = number(lv, "attack");
        z.envelope.decay = number(lv, "decay");
        z.envelope.sustain = number(lv, "sustain");
        z.envelope.release = number(lv, "release");

        // Round robin.
        if (const auto mode = lv.get("seqMode")) {
            const std::string m = lower(trim(mode->first));
            const bool rr = m == "round_robin" || m == "random" || m == "true_random";
            if (m == "random" || m == "true_random") {
                report_.add("seqMode=\"" + m + "\" PLAYS IN TURN (ROUND ROBIN)");
            } else if (!rr && m != "always") {
                report_.add("BAD VALUE: seqMode=\"" + mode->first + "\"");
            }
            const auto pos = number(lv, "seqPosition");
            if (rr && pos && *pos >= 1.0) {
                if (const auto len = number(lv, "seqLength"); len && *len >= 1.0 && *pos > *len) {
                    report_.add("DROPPED: seqPosition PAST seqLength (NEVER PLAYS)");
                    return;
                }
                z.seq_position = *pos;
                // The scope: the element that set the mode (a sample's own
                // mode counts as its group's).
                z.seq_scope = mode->second == 2 ? "groups" + std::to_string(groups_index)
                                                : "group" + std::to_string(groups_index) + "." +
                                                      std::to_string(group_index);
            }
        }
        zones.push_back(std::move(z));
    }

    fs::path folder_;
    double engine_rate_;
};

ImportResult parse(const fs::path& path, double engine_rate)
{
    ImportResult out;
    out.path = path;
    out.name = utf8(path.stem());
    const std::string file_name = utf8(path.filename());

    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        out.error = "FILE MISSING: " + file_name;
        return out;
    }
    const auto size = fs::file_size(path, ec);
    if (ec) {
        out.error = "CANNOT READ: " + file_name;
        return out;
    }
    if (size > max_preset_bytes) {
        out.error = "TOO BIG FOR A PRESET: " + file_name;
        return out;
    }
    const juce::File file(path.wstring().c_str());
    const juce::String text = file.loadFileAsString();
    if (text.trim().isEmpty()) {
        // Bytes that read as no text (a NUL first, say) are not a preset either.
        out.error = size == 0 ? "EMPTY FILE: " + file_name : "BAD XML: " + file_name + " (NOT TEXT)";
        return out;
    }
    juce::XmlDocument doc(text);
    const std::unique_ptr<juce::XmlElement> root = doc.getDocumentElement();
    if (root == nullptr) {
        const std::string why = utf8(doc.getLastParseError());
        out.error = "BAD XML: " + file_name + (why.empty() ? "" : " (" + why + ")");
        return out;
    }
    if (!root->getTagName().equalsIgnoreCase("DecentSampler")) {
        out.error = "NOT A DECENT SAMPLER PRESET: " + file_name + " (<" + utf8(root->getTagName()) + ">)";
        return out;
    }

    Parser parser(path.parent_path(), engine_rate);
    parser.root(*root);
    for (const auto& [name, count] : parser.ignored) {
        parser.report_.add("IGNORED ATTRIBUTE " + name + (count > 1 ? " (" + std::to_string(count) + ")" : ""));
    }

    std::vector<Zone>& zones = parser.zones;
    // Round robin: one group per scope, the zones in seqPosition order.
    std::map<std::string, std::uint32_t> scopes;
    for (Zone& z : zones) {
        if (!z.seq_scope.empty()) {
            const auto [it, added] = scopes.emplace(z.seq_scope, static_cast<std::uint32_t>(scopes.size() + 1));
            z.zone.group = std::min(it->second, engine::KeymapZone::max_group);
        }
    }
    std::stable_sort(zones.begin(), zones.end(),
                     [](const Zone& a, const Zone& b) { return a.seq_position < b.seq_position; });

    if (zones.size() > engine::Keymap::max_zones) {
        parser.report_.add("OVER " + std::to_string(engine::Keymap::max_zones) + " ZONES: " +
                           std::to_string(zones.size() - engine::Keymap::max_zones) + " DROPPED");
        zones.resize(engine::Keymap::max_zones);
    }

    // One AMP envelope per sound: the first zone's.
    if (!zones.empty() && std::any_of(zones.begin(), zones.end(), [](const Zone& z) { return z.envelope.any(); })) {
        const Envelope& e = zones.front().envelope;
        if (std::any_of(zones.begin(), zones.end(), [&](const Zone& z) { return !(z.envelope == e); })) {
            parser.report_.add("ZONES HAVE DIFFERENT ENVELOPES: THE FIRST ZONE'S PLAYS (ONE PER SOUND)");
        }
        engine::AmpEnvelopeSettings env;
        constexpr double max_s = engine::AmpEnvelopeSettings::max_seconds;
        if (e.attack) {
            env.attack_seconds = std::clamp(*e.attack, 0.0, max_s);
        }
        if (e.decay) {
            env.decay_seconds = std::clamp(*e.decay, 0.0, max_s);
        }
        if (e.sustain) {
            env.sustain_level = static_cast<float>(std::clamp(*e.sustain, 0.0, 1.0));
        }
        if (e.release) {
            env.release_seconds = std::clamp(*e.release, 0.0, max_s);
        }
        out.envelope = env;
    }

    for (Zone& z : zones) {
        engine::clamp_keymap_zone(z.zone);
        out.zones.push_back(std::move(z.zone));
    }
    for (const auto& [key, f] : parser.files) {
        if (f.sound.ok && f.sound.sound != nullptr) {
            ++out.samples;
            out.audio_bytes += static_cast<std::uint64_t>(f.sound.sound->frames()) * f.sound.sound->channel_count() *
                               sizeof(float);
        }
    }
    out.report = parser.report_.lines();
    if (out.zones.empty()) {
        out.error = "NO PLAYABLE SAMPLES: " + file_name;
        return out;
    }
    out.ok = true;
    return out;
}

} // namespace

bool is_dspreset_file(const fs::path& path) { return lower(utf8(path.extension())) == ".dspreset"; }

ImportResult import_dspreset(const fs::path& path, double engine_rate)
{
    try {
        return parse(path, engine_rate);
    } catch (const std::exception& e) {
        ImportResult out;
        out.path = path;
        out.name = utf8(path.stem());
        out.error = "IMPORT FAILED: " + utf8(path.filename()) + ": " + e.what();
        return out;
    } catch (...) {
        ImportResult out;
        out.path = path;
        out.name = utf8(path.stem());
        out.error = "IMPORT FAILED: " + utf8(path.filename());
        return out;
    }
}

} // namespace pun::platform
