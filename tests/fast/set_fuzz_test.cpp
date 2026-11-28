// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// SETS (issue #200, ADR 0223): a fuzz test of set.json and the zip. From a
// seeded generator, the stored full set (tests/data/sets/full.json) is
// broken in every way a file can be: values swapped for the wrong type,
// huge or negative numbers, NaN / Infinity as tokens and strings, deep
// nesting, giant arrays and strings, keys removed, the text cut short or
// its bytes flipped; and the zip truncated, its bytes flipped, its sample
// missing, damaged or lying about its size. Every case must give a state
// or a reason (never both, never neither) and never crash; a state that
// comes back must restore into an engine and render. The fast case runs a
// few hundred cases (about 6 s; 13 s in the debug build, which also runs it);
// the slow one 12,000 from other seeds (about 2 minutes). Platform test.

#include "support/stored_sets.hpp"
#include "support/temp_path.hpp"
#include "support/test_samples.hpp"

#include <pun/engine/engine.hpp>
#include <pun/engine/set_state.hpp>
#include <pun/platform/set_file.hpp>

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using pun::engine::SetState;
using pun::platform::SetFile;
using pun::platform::SetReadResult;

namespace {

struct TempDir {
    fs::path dir = pun::test::unique_temp_path("set-fuzz");
    TempDir() { fs::create_directories(dir); }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

// A place in the JSON tree: an object's key or an array's index.
struct Slot {
    juce::var parent;
    juce::Identifier key; // invalid for an array
    int index = -1;
};

void collect_slots(const juce::var& v, std::vector<Slot>& out)
{
    if (auto* o = v.getDynamicObject()) {
        const auto& props = o->getProperties();
        for (int i = 0; i < props.size(); ++i) {
            out.push_back({v, props.getName(i), -1});
            collect_slots(props.getValueAt(i), out);
        }
    } else if (const auto* list = v.getArray()) {
        for (int i = 0; i < list->size(); ++i) {
            out.push_back({v, {}, i});
            collect_slots((*list)[i], out);
        }
    }
}

constexpr const char* marker = "@@FUZZ@@";

// What goes in a slot: raw JSON text (some of it not JSON at all).
std::string nested(int depth, const char* open, const char* close)
{
    std::string s;
    for (int i = 0; i < depth; ++i) {
        s += open;
    }
    s += "0";
    for (int i = 0; i < depth; ++i) {
        s += close;
    }
    return s;
}

std::string giant_array(int n, const std::string& item)
{
    std::string s = "[";
    for (int i = 0; i < n; ++i) {
        s += i == 0 ? "" : ",";
        s += item;
    }
    return s + "]";
}

std::vector<std::string> bad_values()
{
    return {
        // numbers
        "1e308", "-1e308", "1e999", "-1e999", "-0", "-1", "-2147483649", "2147483648", "4294967296",
        "9223372036854775807", "-9223372036854775808", "18446744073709551616", "1e-320", "0.5", "123456789012345678901234567890",
        "65", "256", "-3",
        // NaN / Inf, as tokens and strings
        "NaN", "Infinity", "-Infinity", "nan", "inf", "\"NaN\"", "\"Infinity\"", "\"-inf\"", "\"inf\"", "\"1e999\"",
        // the wrong type
        "null", "true", "false", "\"\"", "\"x\"", "\"sel\"", "\"0001.wav\"", "\"../../evil.wav\"", "[]", "{}",
        "[null]", "[[]]", "{\"a\":1}", "[1,2,3]", "[\"a\",{}]",
        // deep nesting
        nested(10, "[", "]"), nested(63, "[", "]"), nested(65, "[", "]"), nested(1000, "[", "]"),
        nested(100000, "[", "]"), nested(5000, "{\"a\":", "}"),
        // giant arrays and strings
        giant_array(100000, "0"), giant_array(20000, "{}"), giant_array(20000, "[60,0,240,100,false]"),
        giant_array(5000, "{\"modulator\":1,\"target\":\"sound/1/cutoff\",\"from\":-1,\"to\":1}"),
        "\"" + std::string(200000, 'A') + "\"",
        // not quite JSON
        "", "[", "{", "\"unterminated", "1.2.3", "--1", "0x10", "'single'", "\"\\u0000\"", "\"\\ud800\"",
    };
}

class Fuzzer {
public:
    explicit Fuzzer(std::uint32_t seed) : rng_(seed) {}

    std::size_t pick(std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(rng_); }

    // set.json with one value replaced (or a key removed).
    std::string mutate_value(const std::string& json, const std::vector<std::string>& values)
    {
        juce::var root = juce::JSON::parse(juce::String(json));
        std::vector<Slot> slots;
        collect_slots(root, slots);
        const Slot& s = slots[pick(slots.size())];
        const bool remove = pick(8) == 0;
        if (auto* o = s.parent.getDynamicObject()) {
            if (remove) {
                o->removeProperty(s.key);
            } else {
                o->setProperty(s.key, marker);
            }
        } else if (auto* list = s.parent.getArray()) {
            if (remove) {
                list->remove(s.index);
            } else {
                list->set(s.index, marker);
            }
        }
        std::string text = juce::JSON::toString(root, true).toStdString();
        const std::string quoted = std::string("\"") + marker + "\"";
        if (const auto at = text.find(quoted); at != std::string::npos) {
            text.replace(at, quoted.size(), values[pick(values.size())]);
        }
        return text;
    }

    // The text cut short, a byte flipped or replaced, or a run of it repeated.
    std::string mutate_text(std::string text)
    {
        switch (pick(4)) {
        case 0: text.resize(pick(text.size())); break;
        case 1:
            for (std::size_t i = 0, n = 1 + pick(8); i < n; ++i) {
                text[pick(text.size())] ^= static_cast<char>(1 + pick(255));
            }
            break;
        case 2: {
            static const char structural[] = "{}[]\",:\\0e-.";
            for (std::size_t i = 0, n = 1 + pick(4); i < n; ++i) {
                text[pick(text.size())] = structural[pick(sizeof(structural) - 1)];
            }
            break;
        }
        default: {
            const std::size_t at = pick(text.size());
            const std::size_t len = 1 + pick(std::min<std::size_t>(64, text.size() - at));
            const std::string run = text.substr(at, len);
            for (std::size_t i = 0, n = 1 + pick(200); i < n; ++i) {
                text.insert(at, run);
            }
            break;
        }
        }
        return text;
    }

    // A zip's bytes damaged: cut short, bytes flipped (often near the end,
    // where the directory is), or a run zeroed.
    std::string mutate_zip(std::string zip)
    {
        switch (pick(4)) {
        case 0: zip.resize(pick(zip.size())); break;
        case 1:
            for (std::size_t i = 0, n = 1 + pick(8); i < n; ++i) {
                zip[pick(zip.size())] ^= static_cast<char>(1 + pick(255));
            }
            break;
        case 2:
            for (std::size_t i = 0, n = 1 + pick(4); i < n; ++i) {
                const std::size_t tail = std::min<std::size_t>(zip.size(), 160);
                zip[zip.size() - 1 - pick(tail)] ^= static_cast<char>(1 + pick(255));
            }
            break;
        default: {
            const std::size_t at = pick(zip.size());
            const std::size_t len = 1 + pick(std::min<std::size_t>(32, zip.size() - at));
            std::fill_n(zip.begin() + static_cast<std::ptrdiff_t>(at), len, static_cast<char>(pick(2) == 0 ? 0 : 0xFF));
            break;
        }
        }
        return zip;
    }

private:
    std::mt19937 rng_;
};

pun::engine::EngineConfig manual_config()
{
    pun::engine::EngineConfig config = pun::test::manual_pitch_cache({}, 0);
    config.sound_shaper.background = false;
    config.key_analyzer.background = false;
    config.take_copier_background = false;
    return config;
}

// A result is a state or a reason, never both, never neither.
void check_result(const SetReadResult& r, const std::string& what)
{
    INFO(what);
    CHECK(r.state.has_value() == r.reason.empty());
}

std::string bytes_of(const fs::path& p) { return pun::test::file_text(p); }

void write_bytes(const fs::path& p, const std::string& bytes)
{
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << bytes;
}

// A WAV whose header says what it isn't: its data size, channels, bits or
// rate swapped for a damaging value.
std::string lying_wav(const std::string& wav, Fuzzer& f)
{
    std::string w = wav;
    const auto put32 = [&](std::size_t at, std::uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            w[at + static_cast<std::size_t>(i)] = static_cast<char>((v >> (8 * i)) & 0xFF);
        }
    };
    const auto put16 = [&](std::size_t at, std::uint16_t v) {
        w[at] = static_cast<char>(v & 0xFF);
        w[at + 1] = static_cast<char>(v >> 8);
    };
    switch (f.pick(7)) {
    case 0: put32(40, 0xFFFFFFF0u); break;                         // data size: 4 GB
    case 1: put32(40, 0); break;                                   // no data
    case 2: put16(22, static_cast<std::uint16_t>(f.pick(2) == 0 ? 0 : 3 + f.pick(60000))); break; // channels
    case 3: put16(34, static_cast<std::uint16_t>(f.pick(65536))); break; // bits
    case 4: put32(24, f.pick(2) == 0 ? 0u : 0xFFFFFFFFu); break;   // rate
    case 5: put32(16, 0xFFFFFFF0u); break;                         // fmt size
    default: w.resize(f.pick(w.size())); break;                    // cut short
    }
    return w;
}

// The fuzz: `json_cases` mutated set.json texts (read as text, and also
// packed in a zip), `zip_cases` damaged zips. States that come back are
// restored into an engine and rendered for a few blocks.
void fuzz(std::uint32_t seed, int json_cases, int zip_cases)
{
    TempDir t;
    Fuzzer f(seed);
    const std::string base = pun::test::stored_set_json("full");
    const auto values = bad_values();
    const std::string wav = pun::test::stored_tone_wav();

    // The base opens: the fuzz starts from a good set.
    const fs::path good = t.dir / "good.punk3";
    pun::test::pack_set(good, base);
    REQUIRE(SetFile::read(good).state.has_value());
    const std::string good_zip = bytes_of(good);
    const std::string base_without_samples = [&] {
        juce::var root = juce::JSON::parse(juce::String(base));
        root.getDynamicObject()->removeProperty("samples");
        return juce::JSON::toString(root, true).toStdString();
    }();

    pun::engine::Engine engine(manual_config());
    engine.prepare(48000.0, 64);
    std::vector<float> l(64), r(64);
    float* outputs[] = {l.data(), r.data()};
    int states = 0;
    int reasons = 0;
    const auto try_state = [&](const SetReadResult& result) {
        if (!result.state) {
            ++reasons;
            return;
        }
        ++states;
        (void)engine.restore_set(*result.state);
        while (engine.render_shape_next() || engine.analyze_key_next()) {
        }
        (void)engine.push_command(pun::engine::Command::make_note_on(69, 1.0f, 0, 0));
        for (int i = 0; i < 4; ++i) {
            engine.render(outputs, 2, 64);
        }
        (void)engine.push_command(pun::engine::Command::make_note_off(69, 0, 0));
        engine.render(outputs, 2, 64);
    };

    for (int i = 0; i < json_cases; ++i) {
        const std::string text = f.pick(3) == 0 ? f.mutate_text(base) : f.mutate_value(base, values);
        const std::string what = "json case " + std::to_string(i) + " (seed " + std::to_string(seed) + ")";
        const auto from_text = SetFile::from_json(text);
        check_result(from_text, what);
        check_result(SetFile::from_json(text), what); // the same again: no state kept between reads
        const auto library = SetFile::library_from_json(text);
        CHECK((library.reason.empty() || library.sounds.empty()));
        if (i % 4 == 0) { // in a zip, with its sample
            const fs::path p = t.dir / ("json-" + std::to_string(i % 8) + ".punk3");
            pun::test::pack_set(p, text, true, "set.json", f.pick(2) == 0 ? 0 : 6);
            const auto read = SetFile::read(p);
            check_result(read, what + " in a zip");
            try_state(read);
        } else if (i % 4 == 1) {
            try_state(from_text);
        }
    }

    for (int i = 0; i < zip_cases; ++i) {
        const std::string what = "zip case " + std::to_string(i) + " (seed " + std::to_string(seed) + ")";
        const fs::path p = t.dir / ("zip-" + std::to_string(i % 8) + ".punk3");
        switch (f.pick(5)) {
        case 0: { // the sample missing, or named otherwise
            std::error_code ec;
            fs::remove(p, ec);
            juce::ZipFile::Builder zip;
            zip.addEntry(std::make_unique<juce::MemoryInputStream>(base.data(), base.size(), true), 6, "set.json",
                         juce::Time::getCurrentTime());
            if (f.pick(2) == 0) {
                zip.addEntry(std::make_unique<juce::MemoryInputStream>(wav.data(), wav.size(), true), 0,
                             "samples/0002.wav", juce::Time::getCurrentTime());
            }
            juce::FileOutputStream out(pun::test::juce_file(p));
            REQUIRE(zip.writeToStream(out, nullptr));
            break;
        }
        case 1: { // the sample's header lying
            std::error_code ec;
            fs::remove(p, ec);
            const std::string bad = lying_wav(wav, f);
            // Half the time without set.json's "samples" list, so only the
            // WAV's own header says how big it is.
            const std::string& json = f.pick(2) == 0 ? base : base_without_samples;
            juce::ZipFile::Builder zip;
            zip.addEntry(std::make_unique<juce::MemoryInputStream>(json.data(), json.size(), true), 6, "set.json",
                         juce::Time::getCurrentTime());
            zip.addEntry(std::make_unique<juce::MemoryInputStream>(bad.data(), bad.size(), true),
                         static_cast<int>(f.pick(2) * 6), "samples/0001.wav", juce::Time::getCurrentTime());
            juce::FileOutputStream out(pun::test::juce_file(p));
            REQUIRE(zip.writeToStream(out, nullptr));
            break;
        }
        default: // the zip's bytes damaged
            write_bytes(p, f.mutate_zip(good_zip));
            break;
        }
        const auto read = SetFile::read(p);
        check_result(read, what);
        try_state(read);
        // A saved sound's reader goes through the same zip code.
        check_result(SetFile::read_sound(p), what + " as a sound");
    }
    std::printf("fuzz seed %u: %d json + %d zip cases; %d opened, %d refused with a reason\n", seed, json_cases,
                zip_cases, states, reasons);
}

} // namespace

TEST_CASE("a fuzzed set file never crashes and always gives a state or a reason", "[sets][file][fuzz]")
{
    fuzz(200, 300, 300);
}

TEST_CASE("a long fuzz of set files never crashes and always gives a state or a reason", "[sets][file][fuzz][slow]")
{
    for (std::uint32_t seed = 1; seed <= 6; ++seed) {
        fuzz(seed * 7919u, 1000, 1000);
    }
}
