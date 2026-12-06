// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// CUE on a second output device (issue #103, ADR 0128): the cue ring and
// reader (fill, drop, underrun, rate conversion), and the device adapter
// with fake devices: the picker's entries, the cue signal on the second
// device, another rate, a lost or failing device, a main device restart,
// saving, and both callbacks under the audio-thread guard. Platform test:
// links JUCE.

#include "support/fake_audio_device.hpp"
#include "support/realtime_stress.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/audio_device_adapter.hpp>
#include <pun/platform/cue_ring.hpp>
#include <pun/platform/test_tone.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_events/juce_events.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <vector>

using pun::engine::Command;
using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::engine::Event;
using pun::platform::AudioDeviceAdapter;
using pun::platform::CueChoice;
using pun::platform::CueFill;
using pun::platform::CueReader;
using pun::platform::CueRing;
using pun::test::FakeAudioDevice;
using pun::test::FakeDeviceOptions;
using pun::test::FakeDeviceType;

namespace {

struct TypeSpec {
    juce::String name;
    juce::StringArray devices;
    bool whole_devices = false;
    FakeDeviceOptions device{};
    std::map<juce::String, FakeDeviceOptions> per_device{};
};

struct FakeDrivers {
    std::vector<TypeSpec> specs;
    std::vector<TypeSpec> cue_specs; // the cue-only fallback types (DirectSound)
    std::map<juce::String, FakeDeviceType*> types;

    static FakeDeviceType* make(const TypeSpec& spec)
    {
        auto* type = new FakeDeviceType(spec.name, spec.devices, spec.whole_devices, spec.device);
        for (const auto& [name, options] : spec.per_device) {
            type->set_device_options(name, options);
        }
        return type;
    }

    AudioDeviceAdapter::Options options()
    {
        AudioDeviceAdapter::Options o;
        o.device_types = [this](juce::OwnedArray<juce::AudioIODeviceType>& list) {
            for (const auto& spec : specs) {
                types[spec.name] = make(spec);
                list.add(types[spec.name]);
            }
        };
        o.cue_device_types = [this](juce::OwnedArray<juce::AudioIODeviceType>& list) {
            for (const auto& spec : cue_specs) {
                types[spec.name] = make(spec);
                list.add(types[spec.name]);
            }
        };
        return o;
    }
};

// MAIN: "Speakers" (2 outputs); another device "Headphones".
std::vector<TypeSpec> speakers_and_headphones()
{
    return {{pun::platform::wasapi_shared_type_name, {"Speakers", "Headphones"}, false, {}, {}}};
}

FakeAudioDevice& main_device(AudioDeviceAdapter& adapter)
{
    auto* device = dynamic_cast<FakeAudioDevice*>(adapter.manager().getCurrentAudioDevice());
    REQUIRE(device != nullptr);
    return *device;
}

FakeAudioDevice& cue_device(AudioDeviceAdapter& adapter)
{
    auto* device = dynamic_cast<FakeAudioDevice*>(adapter.cue_device());
    REQUIRE(device != nullptr);
    return *device;
}

float peak(const std::vector<float>& v, std::size_t from = 0)
{
    float p = 0.0f;
    for (std::size_t i = from; i < v.size(); ++i) {
        p = std::max(p, std::abs(v[i]));
    }
    return p;
}

void append(std::vector<float>& to, const std::vector<float>& block)
{
    to.insert(to.end(), block.begin(), block.end());
}

// Feeds a ring with `frames` frames of `value(i)` (L) and -value(i) (R).
template <typename F>
void feed(CueRing& ring, std::uint32_t start, std::uint32_t frames, F value)
{
    std::vector<float> l(frames);
    std::vector<float> r(frames);
    for (std::uint32_t i = 0; i < frames; ++i) {
        l[i] = value(start + i);
        r[i] = -l[i];
    }
    REQUIRE(ring.write(l.data(), r.data(), frames));
}

void drain(Engine& engine)
{
    Event e{};
    while (engine.pop_event(e)) {
    }
}

// Issue #288: the adapter's log lines, and whether one contains `text`.
struct LogLines {
    std::vector<juce::String> lines;
    void attach(AudioDeviceAdapter& adapter)
    {
        adapter.on_log = [this](const juce::String& line) { lines.push_back(line); };
    }
    [[nodiscard]] bool has(const juce::String& text) const
    {
        return std::any_of(lines.begin(), lines.end(), [&](const juce::String& l) { return l.contains(text); });
    }
    [[nodiscard]] int count(const juce::String& text) const
    {
        return static_cast<int>(
            std::count_if(lines.begin(), lines.end(), [&](const juce::String& l) { return l.contains(text); }));
    }
};

// Issue #288: the UI's ticks from `from` to `to` ms, every 100 ms: the main
// device calls back (128 frames), the cue device too if `cue_frames` > 0,
// then poll().
void run(AudioDeviceAdapter& adapter, double from, double to, int cue_frames)
{
    for (double t = from; t <= to; t += 100.0) {
        (void)main_device(adapter).process(128);
        if (auto* cue = dynamic_cast<FakeAudioDevice*>(adapter.cue_device()); cue != nullptr && cue_frames > 0) {
            (void)cue->process(cue_frames);
        }
        adapter.poll(t);
    }
}

} // namespace

TEST_CASE("CUE ring: the fill levels, a full ring drops the block, frames pass bit for bit at one rate",
          "[platform][cue]")
{
    const CueFill fill = CueFill::for_blocks(128, 1.0, 128);
    CHECK(fill.target == 256);
    CHECK(fill.high == 512);
    CHECK(fill.ring_frames == 4096);
    const CueFill big = CueFill::for_blocks(64, 1.0, 512); // a main block larger than the cue's
    CHECK(big.target == 1024);
    CHECK(big.high == 2048);
    CHECK(CueFill::for_blocks(441, 48000.0 / 44100.0, 64).target == 2 * 480);

    CueRing ring(fill.ring_frames);
    CHECK(ring.capacity() == 4096);
    CueReader reader;
    reader.reset(&ring, 1.0, fill);
    auto ramp = [](std::uint32_t i) { return static_cast<float>(i) * 1e-4f; };

    std::vector<float> l(128);
    std::vector<float> r(128);
    feed(ring, 0, 128, ramp);
    reader.read(l.data(), r.data(), 128);
    CHECK(peak(l) == 0.0f); // waiting for 256 frames
    feed(ring, 128, 128, ramp);
    reader.read(l.data(), r.data(), 128); // plays frames 0..127 (fading in over 64)
    CHECK(l[100] == ramp(100));
    CHECK(r[100] == -ramp(100));
    CHECK(std::abs(l[32] - 0.5f * ramp(32)) < 1e-7f);
    for (std::uint32_t b = 2; b < 10; ++b) {
        feed(ring, 128 * b, 128, ramp);
        reader.read(l.data(), r.data(), 128);
        for (std::uint32_t i = 0; i < 128; ++i) {
            REQUIRE(l[i] == ramp(128 * (b - 1) + i)); // bit for bit, one block behind
            REQUIRE(r[i] == -ramp(128 * (b - 1) + i));
        }
    }
    CHECK(reader.drops() == 0);
    CHECK(reader.underruns() == 0);

    // A ring that cannot take a block drops it (the producer is never blocked).
    CueRing small(256);
    std::vector<float> block(200, 0.5f);
    CHECK(small.write(block.data(), block.data(), 200));
    CHECK_FALSE(small.write(block.data(), block.data(), 200));
    CHECK(small.overflows() == 1);
    CHECK(small.available() == 200);
}

TEST_CASE("CUE reader: more than four buffers drops to two, an empty ring fades out and waits",
          "[platform][cue]")
{
    const CueFill fill = CueFill::for_blocks(128, 1.0, 128);
    CueRing ring(fill.ring_frames);
    CueReader reader;
    reader.reset(&ring, 1.0, fill);
    auto ramp = [](std::uint32_t i) { return 0.25f + static_cast<float>(i) * 1e-5f; };
    std::vector<float> l(128);
    std::vector<float> r(128);

    // The main device runs ahead: 5 blocks (640 > 512) before the cue reads.
    for (std::uint32_t b = 0; b < 5; ++b) {
        feed(ring, 128 * b, 128, ramp);
    }
    reader.read(l.data(), r.data(), 128);
    CHECK(reader.drops() == 1);
    CHECK(ring.available() == 256 - 128); // dropped to the target, then read a block
    CHECK(l[127] == ramp(640 - 256 + 127)); // the oldest 384 frames were dropped

    // The cue device runs ahead: no more input. The next read finds 128
    // frames, fewer than a block plus one: it fades out from the last frame.
    reader.read(l.data(), r.data(), 128);
    CHECK(reader.underruns() == 1);
    const float last = ramp(640 - 256 + 127);
    CHECK(std::abs(l[0] - last * 63.0f / 64.0f) < 1e-6f);
    CHECK(l[63] == 0.0f);
    CHECK(peak(l, 63) == 0.0f);
    for (std::size_t i = 1; i < 64; ++i) {
        REQUIRE(std::abs(l[i]) <= std::abs(l[i - 1])); // falls smoothly
    }
    // Waits for the target again: silence until 256 frames are there.
    reader.read(l.data(), r.data(), 128);
    CHECK(peak(l) == 0.0f);
    CHECK(reader.underruns() == 1);
    feed(ring, 640, 128, ramp); // 256 now
    reader.read(l.data(), r.data(), 128);
    CHECK(l[0] == 0.0f); // fades in
    CHECK(l[127] == ramp(640 - 128 + 127));

    SECTION("one output gets the mean of L and R")
    {
        feed(ring, 768, 128, ramp);
        reader.read(l.data(), nullptr, 128);
        CHECK(std::abs(l[100]) < 1e-7f); // (x + -x) / 2
    }
}

TEST_CASE("CUE reader converts linearly between the main rate and the cue device's", "[platform][cue]")
{
    for (const double cue_rate : {44100.0, 96000.0}) {
        const double main_rate = 48000.0;
        const double ratio = main_rate / cue_rate;
        const CueFill fill = CueFill::for_blocks(128, ratio, 128);
        CueRing ring(fill.ring_frames);
        CueReader reader;
        reader.reset(&ring, ratio, fill);
        const double hz = 440.0;
        auto sine = [&](std::uint32_t i) {
            return static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * hz * i / main_rate));
        };
        std::vector<float> out;
        std::vector<float> l(128);
        std::vector<float> r(128);
        std::uint32_t written = 0;
        for (int b = 0; b < 200; ++b) {
            // The main device writes as many frames as the cue device plays,
            // on average (one block per 128 x ratio frames).
            while (written < static_cast<std::uint32_t>((b + 3) * 128 * ratio)) {
                feed(ring, written, 64, sine);
                written += 64;
            }
            reader.read(l.data(), r.data(), 128);
            append(out, l);
        }
        CHECK(reader.underruns() == 0);
        CHECK(reader.drops() == 0);
        // Once playing, output frame j is source frame (j - start) x ratio
        // for some start: find it from the first non-zero frame's block and
        // check the whole run against the exact sine.
        std::size_t start = 0;
        while (start < out.size() && out[start] == 0.0f) {
            ++start;
        }
        REQUIRE(start < 2000);
        start -= start % 128; // reading starts on a block
        double worst = 0.0;
        for (std::size_t j = start + 64; j < out.size(); ++j) { // past the fade-in
            const double t = static_cast<double>(j - start) * ratio;
            const double expected = 0.5 * std::sin(2.0 * std::numbers::pi * hz * t / main_rate);
            worst = std::max(worst, std::abs(out[j] - expected));
        }
        CHECK(worst < 2e-3); // linear interpolation of a 440 Hz sine
    }
}

TEST_CASE("CUE device: the picker lists the main device's pairs, then the other output devices",
          "[platform][device][cue]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeDrivers drivers;

    SECTION("the main device's type, without the main device")
    {
        FakeDeviceOptions four;
        four.outputs = 4;
        drivers.specs = {{pun::platform::wasapi_shared_type_name, {"Interface", "Headphones", "Speakers"}, false, {},
                          {{"Interface", four}}}};
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open() == "");
        const auto choices = adapter.cue_choices();
        REQUIRE(choices.size() == 4);
        CHECK(choices[0].kind == CueChoice::Kind::none);
        CHECK(choices[1].kind == CueChoice::Kind::pair);
        CHECK(choices[1].pair == 1);
        CHECK(choices[1].label == "Out 3/4");
        CHECK(choices[2].kind == CueChoice::Kind::device);
        CHECK(choices[2].type == pun::platform::wasapi_shared_type_name);
        CHECK(choices[2].device == "Headphones");
        CHECK(choices[2].label == "Headphones 1/2");
        CHECK(choices[3].device == "Speakers");
        const auto s = adapter.status();
        CHECK(s.cue_available);
        CHECK(s.cue_devices == 2);
        CHECK(adapter.cue_choice().kind == CueChoice::Kind::none);
    }
    SECTION("ASIO: WASAPI shared instead")
    {
        drivers.specs = {{pun::platform::asio_type_name, {"Interface ASIO"}, true, {}, {}},
                         {pun::platform::wasapi_shared_type_name, {"Speakers", "Headphones"}, false, {}, {}}};
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open() == "");
        REQUIRE(adapter.status().type_name == pun::platform::asio_type_name);
        const auto choices = adapter.cue_choices();
        REQUIRE(choices.size() == 3);
        CHECK(choices[1].type == pun::platform::wasapi_shared_type_name);
        CHECK(choices[1].device == "Speakers");
        CHECK(choices[2].device == "Headphones");
        const auto s = adapter.status();
        CHECK_FALSE(s.cue_available); // no pair: 2 outputs
        CHECK(s.cue_devices == 2);
        CHECK(s.can_cue());
    }
    SECTION("ASIO and WASAPI listing none: DirectSound")
    {
        drivers.specs = {{pun::platform::asio_type_name, {"Interface ASIO"}, true, {}, {}},
                         {pun::platform::wasapi_shared_type_name, {}, false, {}, {}}};
        drivers.cue_specs = {{pun::platform::directsound_type_name, {"Laptop Jack"}, false, {}, {}}};
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open() == "");
        const auto choices = adapter.cue_choices();
        REQUIRE(choices.size() == 2);
        CHECK(choices[1].type == pun::platform::directsound_type_name);
        CHECK(choices[1].device == "Laptop Jack");
        REQUIRE(adapter.choose_cue(choices[1]) == "");
        CHECK(adapter.status().cue_device_open);
        CHECK(adapter.status().cue_live);
    }
    SECTION("one device only: CUE is unavailable")
    {
        drivers.specs = {{pun::platform::wasapi_shared_type_name, {"Speakers"}, false, {}, {}}};
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open() == "");
        CHECK(adapter.cue_choices().size() == 1);
        CHECK_FALSE(adapter.status().can_cue());
    }
}

TEST_CASE("CUE device: a cued track plays on the second device, not on MAIN, as it would on a pair",
          "[platform][device][cue]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    auto setup_engine = [](Engine& engine) {
        REQUIRE(engine.set_cue_mix(0.0f)); // CUE alone
        REQUIRE(engine.set_track_cue(0, true));
        engine.publish(pun::platform::make_test_tone_snapshot());
    };
    const int blocks = 40;

    // Reference: the same engine on a 4-output device, CUE on outs 3/4.
    std::vector<float> pair_l;
    {
        FakeDrivers drivers;
        FakeDeviceOptions four;
        four.outputs = 4;
        drivers.specs = {{pun::platform::wasapi_shared_type_name, {"Interface"}, false, four, {}}};
        Engine engine;
        setup_engine(engine);
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open() == "");
        REQUIRE(adapter.set_cue_pair(1) == "");
        (void)main_device(adapter).process(128);
        REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f, 0)));
        for (int b = 0; b < blocks; ++b) {
            append(pair_l, main_device(adapter).process(128)[2]);
        }
    }
    REQUIRE(peak(pair_l) > 0.01f);

    FakeDrivers drivers;
    drivers.specs = speakers_and_headphones();
    Engine engine;
    setup_engine(engine);
    AudioDeviceAdapter adapter(engine, drivers.options());
    REQUIRE(adapter.open() == "");
    REQUIRE(adapter.status().output_device == "Speakers");
    REQUIRE(adapter.set_cue_device(pun::platform::wasapi_shared_type_name, "Headphones") == "");
    auto s = adapter.status();
    CHECK(s.cue_device_open);
    CHECK(s.cue_device_name == "Headphones");
    CHECK(s.cue_device_type == pun::platform::wasapi_shared_type_name);
    CHECK(s.cue_device_rate == 48000.0);
    CHECK(s.cue_device_buffer == 32); // the smallest it accepts
    CHECK(s.cue_live);
    CHECK(s.cue_problem.isEmpty());
    CHECK(s.output_channels == 2); // MAIN's device unchanged
    CHECK(engine.cue_output() == 2); // after the device's two outputs
    CHECK(adapter.cue_choice().kind == CueChoice::Kind::device);
    CHECK(adapter.cue_choice().device == "Headphones");

    auto& main = main_device(adapter);
    auto& cue = cue_device(adapter);
    std::vector<float> main_out;
    std::vector<float> cue_l;
    (void)main.process(128);
    for (int i = 0; i < 4; ++i) {
        (void)cue.process(32);
    }
    REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f, 0)));
    for (int b = 0; b < blocks; ++b) {
        append(main_out, main.process(128)[0]);
        for (int i = 0; i < 4; ++i) {
            append(cue_l, cue.process(32)[0]);
        }
    }
    CHECK(engine.cue_live());
    CHECK(peak(main_out, 20 * 128) == 0.0f); // past the 20 ms move: not on MAIN
    REQUIRE(peak(cue_l) > 0.01f);

    // The cue device plays exactly the pair's signal, some frames later.
    std::size_t delay = 0;
    bool found = false;
    for (; delay < 1024 && !found; ++delay) {
        bool same = true;
        for (std::size_t i = 2 * 128; i + delay < cue_l.size() && same; ++i) {
            same = std::abs(cue_l[i + delay] - pair_l[i]) < 1e-6f;
        }
        found = same;
    }
    CHECK(found);
    CHECK(delay - 1 <= 2 * 128 + 32); // within the fill target and a cue buffer
    s = adapter.status();
    CHECK(s.cue_drops == 0);
    CHECK(s.cue_underruns == 0);

    SECTION("none closes it and the cued track is on MAIN again")
    {
        REQUIRE(adapter.choose_cue(adapter.cue_choices()[0]) == "");
        CHECK(adapter.cue_device() == nullptr);
        CHECK(engine.cue_output() == Engine::cue_output_none);
        CHECK_FALSE(adapter.status().cue_live);
        std::vector<float> again;
        for (int b = 0; b < 20; ++b) {
            append(again, main.process(128)[0]);
        }
        CHECK(peak(again, 10 * 128) > 0.01f);
    }
    SECTION("a pair replaces the device (none on this one: not live)")
    {
        REQUIRE(adapter.set_cue_pair(1) == "");
        CHECK(adapter.cue_device() == nullptr);
        CHECK(adapter.status().cue_device_name.isEmpty());
        CHECK_FALSE(adapter.status().cue_live);
    }
}

TEST_CASE("CUE device at another rate: opened at its own, converted", "[platform][device][cue]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    FakeDrivers drivers;
    FakeDeviceOptions only_441;
    only_441.rates = {44100.0};
    only_441.buffer_sizes = {};
    only_441.default_buffer = 441;
    drivers.specs = {{pun::platform::wasapi_shared_type_name, {"Speakers", "Headphones"}, false, {},
                      {{"Headphones", only_441}}}};
    Engine engine;
    REQUIRE(engine.set_cue_mix(0.0f));
    REQUIRE(engine.set_track_cue(0, true));
    engine.publish(pun::platform::make_test_tone_snapshot());
    AudioDeviceAdapter adapter(engine, drivers.options());
    REQUIRE(adapter.open() == "");
    REQUIRE(adapter.status().sample_rate == 48000.0);
    REQUIRE(adapter.set_cue_device(pun::platform::wasapi_shared_type_name, "Headphones") == "");
    const auto s = adapter.status();
    CHECK(s.cue_device_rate == 44100.0);
    CHECK(s.cue_device_buffer == 441);

    auto& main = main_device(adapter);
    auto& cue = cue_device(adapter);
    (void)main.process(480);
    REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f, 0)));
    std::vector<float> cue_l;
    for (int b = 0; b < 60; ++b) { // 10 ms each: 480 frames at 48 kHz, 441 at 44.1 kHz
        (void)main.process(480);
        append(cue_l, cue.process(441)[0]);
    }
    CHECK(peak(cue_l) > 0.01f);
    CHECK(adapter.status().cue_underruns == 0);
    CHECK(adapter.status().cue_drops == 0);
}

TEST_CASE("CUE device lost, failing or gone: cued tracks back on MAIN, reported, reopened when back",
          "[platform][device][cue]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    FakeDrivers drivers;
    drivers.specs = speakers_and_headphones();
    Engine engine;
    REQUIRE(engine.set_track_cue(0, true));
    engine.publish(pun::platform::make_test_tone_snapshot());
    AudioDeviceAdapter adapter(engine, drivers.options());
    int changes = 0;
    adapter.on_change = [&changes] { ++changes; };
    REQUIRE(adapter.open() == "");
    auto* type = drivers.types[pun::platform::wasapi_shared_type_name];

    auto on_main = [&] {
        std::vector<float> out;
        for (int b = 0; b < 20; ++b) {
            append(out, main_device(adapter).process(128)[0]);
        }
        return peak(out, 10 * 128) > 0.01f;
    };

    SECTION("lost while open")
    {
        REQUIRE(adapter.set_cue_device(pun::platform::wasapi_shared_type_name, "Headphones") == "");
        (void)main_device(adapter).process(128);
        REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f, 0)));
        CHECK_FALSE(on_main());
        const int before = changes;
        type->remove_device("Headphones");
        auto s = adapter.status();
        CHECK_FALSE(s.cue_device_open);
        CHECK_FALSE(s.cue_live);
        CHECK(s.cue_problem.contains("CUE device lost: Headphones"));
        CHECK(s.cue_problem.contains("Cued tracks are on MAIN"));
        CHECK(s.cue_device_name == "Headphones"); // still the choice
        CHECK(changes > before);
        CHECK(engine.cue_output() == Engine::cue_output_none);
        CHECK(on_main());
        adapter.manager().dispatchPendingMessages();
        adapter.poll(0.0);
        CHECK(adapter.cue_device() == nullptr); // not retried while gone

        type->add_device("Headphones");
        s = adapter.status();
        CHECK(s.cue_device_open);
        CHECK(s.cue_live);
        CHECK(s.cue_problem.isEmpty());
        CHECK_FALSE(on_main());
    }
    SECTION("a device that fails to open")
    {
        type->fail_to_open("Headphones");
        const juce::String error = adapter.set_cue_device(pun::platform::wasapi_shared_type_name, "Headphones");
        CHECK(error.contains("CUE device did not open: Headphones"));
        const auto s = adapter.status();
        CHECK_FALSE(s.cue_device_open);
        CHECK(s.cue_problem == error);
        CHECK_FALSE(s.cue_live);
        CHECK(engine.cue_output() == Engine::cue_output_none);
        REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f, 0)));
        CHECK(on_main());
    }
    SECTION("a driver error on the cue device closes it")
    {
        REQUIRE(adapter.set_cue_device(pun::platform::wasapi_shared_type_name, "Headphones") == "");
        type->remove_device("Speakers2"); // a list change that keeps it: nothing changes
        CHECK(adapter.status().cue_device_open);
        cue_device(adapter).report_error("device invalidated");
        CHECK(adapter.status().cue_device_open); // seen by poll(), on the message thread
        adapter.poll(0.0);
        const auto s = adapter.status();
        CHECK_FALSE(s.cue_device_open);
        CHECK(s.cue_problem.contains("CUE device error: Headphones"));
        CHECK(engine.cue_output() == Engine::cue_output_none);
    }
}

TEST_CASE("CUE device: a main device restart reopens it at the new rate", "[platform][device][cue]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    FakeDrivers drivers;
    drivers.specs = speakers_and_headphones();
    Engine engine;
    AudioDeviceAdapter adapter(engine, drivers.options());
    REQUIRE(adapter.open() == "");
    REQUIRE(adapter.set_cue_device(pun::platform::wasapi_shared_type_name, "Headphones") == "");
    const auto* first = adapter.cue_device();
    REQUIRE(first != nullptr);

    auto setup = adapter.manager().getAudioDeviceSetup();
    setup.sampleRate = 96000.0;
    setup.bufferSize = 256;
    REQUIRE(adapter.manager().setAudioDeviceSetup(setup, true) == "");
    adapter.manager().dispatchPendingMessages();
    auto s = adapter.status();
    CHECK(s.sample_rate == 96000.0);
    CHECK(s.cue_device_open);
    CHECK(s.cue_device_rate == 96000.0);
    CHECK(engine.cue_output() == 2);
    (void)main_device(adapter).process(256);
    (void)cue_device(adapter).process(32);

    SECTION("a restart without a change message: poll() reopens it")
    {
        // The main device stops and starts again by itself (a driver reset).
        auto* type = drivers.types[pun::platform::wasapi_shared_type_name];
        const int opened = type->creations("Headphones");
        const auto prepares = adapter.prepares();
        main_device(adapter).restart();
        CHECK(adapter.prepares() == prepares + 1);
        CHECK(type->creations("Headphones") == opened); // not yet
        adapter.poll(0.0);
        CHECK(adapter.status().cue_device_open);
        CHECK(type->creations("Headphones") == opened + 1);
    }
    SECTION("the main device closes: the cue device closes, and opens with the next")
    {
        adapter.close();
        CHECK(adapter.cue_device() == nullptr);
        CHECK(adapter.status().cue_device_name == "Headphones");
        REQUIRE(adapter.open() == "");
        CHECK(adapter.status().cue_device_open);
    }
}

TEST_CASE("CUE device: saved with the device settings and restored when it is there", "[platform][device][cue]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    FakeDrivers drivers;
    drivers.specs = speakers_and_headphones();
    std::unique_ptr<juce::XmlElement> state;
    {
        Engine engine;
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open() == "");
        CHECK(adapter.state() == nullptr); // an automatic choice
        REQUIRE(adapter.set_cue_device(pun::platform::wasapi_shared_type_name, "Headphones") == "");
        state = adapter.state();
        REQUIRE(state != nullptr); // choosing a cue device makes the setup the player's
        CHECK(state->getStringAttribute("cueDeviceType") == pun::platform::wasapi_shared_type_name);
        CHECK(state->getStringAttribute("cueDeviceName") == "Headphones");
        CHECK(state->getStringAttribute("audioOutputDeviceName") == "Speakers");
        CHECK_FALSE(state->hasAttribute("cuePair"));
    }
    {
        Engine engine;
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open(state.get()) == "");
        const auto s = adapter.status();
        CHECK(s.output_device == "Speakers");
        CHECK(s.cue_device_open);
        CHECK(s.cue_device_name == "Headphones");
        CHECK(engine.cue_output() == 2);

        REQUIRE(adapter.set_cue_device({}, {}) == "");
        const auto none = adapter.state();
        REQUIRE(none != nullptr);
        CHECK_FALSE(none->hasAttribute("cueDeviceName"));
    }
    {
        drivers.specs[0].devices = {"Speakers"}; // not there now
        Engine engine;
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open(state.get()) == "");
        const auto s = adapter.status();
        CHECK(s.open);
        CHECK_FALSE(s.cue_device_open);
        CHECK(s.cue_device_name == "Headphones"); // kept, and saved again
        CHECK(s.cue_problem.contains("CUE device not found: Headphones"));
        CHECK(adapter.state()->getStringAttribute("cueDeviceName") == "Headphones");
        drivers.types[pun::platform::wasapi_shared_type_name]->add_device("Headphones");
        CHECK(adapter.status().cue_device_open); // plugged in: opened
    }
}

TEST_CASE("CUE device: both callbacks run under the engine's audio-thread guard without violations",
          "[platform][device][cue][realtime][rt-guard]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::test::ViolationLog log;
    {
        EngineConfig config;
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.publish(pun::platform::make_test_tone_snapshot());
        REQUIRE(engine.set_track_cue(0, true));
        FakeDrivers drivers;
        FakeDeviceOptions only_441;
        only_441.rates = {44100.0};
        drivers.specs = {{pun::platform::wasapi_shared_type_name, {"Speakers", "Headphones", "Other"}, false, {},
                          {{"Other", only_441}}}};
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open() == "");
        std::uint64_t glitches = 0; // drops and underruns seen (the paths ran)
        for (int i = 0; i < 300; ++i) {
            if (i % 50 == 0) { // switch devices (message thread): reopen, the other rate, none
                const char* names[] = {"Headphones", "Other", "", "Headphones", "Other", ""};
                const juce::String name = names[(i / 50) % 6];
                glitches += adapter.status().cue_drops + adapter.status().cue_underruns;
                (void)adapter.set_cue_device(name.isNotEmpty() ? pun::platform::wasapi_shared_type_name : "", name);
            }
            if (i % 7 == 0) {
                (void)engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(48 + i % 24), 0.7f, 0));
            }
            // Uneven: the cue device sometimes runs ahead (underruns), sometimes behind (drops).
            (void)main_device(adapter).process(i % 40 < 20 ? 128 : 64, 0.25f);
            if (auto* cue = dynamic_cast<FakeAudioDevice*>(adapter.cue_device())) {
                (void)cue->process(96);
                if (i % 40 >= 30) {
                    (void)cue->process(96);
                }
            }
            drain(engine);
        }
        CHECK(glitches > 0);
    }
    CHECK(log.total() == 0);
}

TEST_CASE("CUE device that opens but never calls back: retried at its default buffer, then not running, on MAIN",
          "[platform][device][cue]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    FakeDrivers drivers;
    drivers.specs = speakers_and_headphones();
    Engine engine;
    REQUIRE(engine.set_track_cue(0, true));
    engine.publish(pun::platform::make_test_tone_snapshot());
    AudioDeviceAdapter adapter(engine, drivers.options());
    LogLines log;
    log.attach(adapter);
    int changes = 0;
    adapter.on_change = [&changes] { ++changes; };
    REQUIRE(adapter.open() == "");
    auto* type = drivers.types[pun::platform::wasapi_shared_type_name];
    REQUIRE(adapter.set_cue_device(pun::platform::wasapi_shared_type_name, "Headphones") == "");
    REQUIRE(adapter.cue_device() != nullptr);
    CHECK(adapter.cue_device()->getCurrentBufferSizeSamples() == 32);
    CHECK(log.has("cue device: chosen: \"Windows Audio\" \"Headphones\""));
    CHECK(log.has("cue device: opening \"Windows Audio\" \"Headphones\": 48000 Hz (main 48000 Hz), buffer 32 "
                  "(the smallest listed; default 128), 2 of 2 outputs"));
    CHECK(log.has("cue device: opened \"Headphones\": 48000 Hz, buffer 32 (asked 32), 2 outputs"));

    // Its callback never runs (the test never calls it). Within the time: nothing.
    run(adapter, 0.0, 500.0, 0);
    CHECK(adapter.status().cue_device_open);
    CHECK(adapter.status().cue_problem.isEmpty());
    // Past it: once more at its default buffer.
    const int created = type->creations("Headphones");
    run(adapter, 600.0, 600.0, 0);
    REQUIRE(adapter.cue_device() != nullptr);
    CHECK(type->creations("Headphones") == created + 1);
    CHECK(adapter.cue_device()->getCurrentBufferSizeSamples() == 128);
    CHECK(log.has("cue device: not running: no callback in 600 ms at buffer 32; trying its default buffer"));
    CHECK(log.has("buffer 128 (its default, the retry; default 128)"));
    CHECK(adapter.status().cue_problem.isEmpty());

    // Not at that either: not running, like a lost device.
    const int before = changes;
    run(adapter, 700.0, 1300.0, 0);
    auto s = adapter.status();
    CHECK_FALSE(s.cue_device_open);
    CHECK_FALSE(s.cue_live);
    CHECK(s.cue_problem == "CUE device not running: Headphones. Cued tracks are on MAIN.");
    CHECK(s.cue_problem.toUpperCase() == "CUE DEVICE NOT RUNNING: HEADPHONES. CUED TRACKS ARE ON MAIN.");
    CHECK(s.cue_device_name == "Headphones"); // still the choice
    CHECK(changes > before);
    CHECK(engine.cue_output() == Engine::cue_output_none);
    CHECK(log.has("cue device: not running: no callback in 600 ms since it opened"));
    CHECK(log.has("cue device: closed \"Headphones\" (CUE device not running: Headphones) after 0 callbacks, 0 frames"));
    CHECK(log.has("cue device: CUE device not running: Headphones. Cued tracks are on MAIN."));

    // The cued track plays on MAIN.
    REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f, 0)));
    std::vector<float> out;
    for (int b = 0; b < 20; ++b) {
        append(out, main_device(adapter).process(128)[0]);
    }
    CHECK(peak(out, 10 * 128) > 0.01f);

    // Not retried by itself; retried on the next main restart.
    run(adapter, 1400.0, 3000.0, 0);
    CHECK(adapter.cue_device() == nullptr);
    main_device(adapter).restart();
    adapter.poll(3100.0);
    CHECK(adapter.cue_device() != nullptr);
    CHECK(log.has("cue device: the main device started again (48000 Hz, buffer "));

    SECTION("or on a new pick")
    {
        adapter.close();
        REQUIRE(adapter.open() == "");
        CHECK(adapter.status().cue_device_open);
        REQUIRE(adapter.set_cue_device({}, {}) == "");
        REQUIRE(adapter.set_cue_device(pun::platform::wasapi_shared_type_name, "Headphones") == "");
        CHECK(adapter.status().cue_device_open);
        CHECK(adapter.status().cue_problem.isEmpty());
    }
}

TEST_CASE("CUE device that runs only at its default buffer: opens on the retry, and at that from then on",
          "[platform][device][cue]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    FakeDrivers drivers;
    FakeDeviceOptions picky;
    picky.runs_only_at_default_buffer = true; // listed 32 ... 512, default 128
    drivers.specs = {{pun::platform::wasapi_shared_type_name, {"Speakers", "Headphones"}, false, {},
                      {{"Headphones", picky}}}};
    Engine engine;
    REQUIRE(engine.set_cue_mix(0.0f));
    REQUIRE(engine.set_track_cue(0, true));
    engine.publish(pun::platform::make_test_tone_snapshot());
    AudioDeviceAdapter adapter(engine, drivers.options());
    LogLines log;
    log.attach(adapter);
    REQUIRE(adapter.open() == "");
    REQUIRE(adapter.set_cue_device(pun::platform::wasapi_shared_type_name, "Headphones") == "");
    CHECK(adapter.cue_device()->getCurrentBufferSizeSamples() == 32);

    run(adapter, 0.0, 600.0, 32); // called, but its callback does not run at 32
    REQUIRE(adapter.cue_device() != nullptr);
    CHECK(adapter.cue_device()->getCurrentBufferSizeSamples() == 128);
    CHECK(adapter.status().cue_callbacks == 0);
    CHECK(log.count("trying its default buffer") == 1);

    REQUIRE(engine.push_command(Command::make_note_on(pun::platform::test_tone_root_key, 0.8f, 0)));
    std::vector<float> cue_l;
    for (int b = 0; b < 30; ++b) {
        (void)main_device(adapter).process(128);
        append(cue_l, cue_device(adapter).process(128)[0]);
        adapter.poll(700.0 + 100.0 * b);
    }
    auto s = adapter.status();
    CHECK(s.cue_device_open);
    CHECK(s.cue_live);
    CHECK(s.cue_problem.isEmpty());
    CHECK(s.cue_device_buffer == 128);
    CHECK(s.cue_callbacks == 30);
    CHECK(s.cue_frames == 30 * 128);
    CHECK(peak(cue_l) > 0.01f); // the cue plays there
    CHECK(log.has("cue device: \"Headphones\" runs at its default buffer, 128; opened at that for the rest of the session"));

    // A main restart opens it at its default buffer straight away.
    main_device(adapter).restart();
    adapter.poll(4000.0);
    REQUIRE(adapter.cue_device() != nullptr);
    CHECK(adapter.cue_device()->getCurrentBufferSizeSamples() == 128);
    CHECK(log.has("buffer 128 (its default: it ran only at that; default 128)"));
    run(adapter, 4100.0, 5000.0, 128);
    CHECK(adapter.status().cue_device_open);
    CHECK(log.count("trying its default buffer") == 1);
}

TEST_CASE("CUE device that stops calling back: not running; its counters logged while it runs",
          "[platform][device][cue]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    FakeDrivers drivers;
    drivers.specs = speakers_and_headphones();
    Engine engine;
    AudioDeviceAdapter adapter(engine, drivers.options());
    LogLines log;
    log.attach(adapter);
    REQUIRE(adapter.open() == "");
    REQUIRE(adapter.set_cue_device(pun::platform::wasapi_shared_type_name, "Headphones") == "");

    run(adapter, 0.0, 5000.0, 32); // 51 ticks
    auto s = adapter.status();
    CHECK(s.cue_callbacks == 51);
    CHECK(s.cue_frames == 51 * 32);
    CHECK(log.count("cue device: \"Headphones\": ") == 1); // at 5 s
    CHECK(log.has("cue device: \"Headphones\": 51 callbacks, 1632 frames, ")); // the main runs ahead: drops
    CHECK(log.has(" drops, "));
    CHECK(log.has(" underruns, "));
    CHECK(log.has(" blocks lost to a full ring; ring "));

    SECTION("the main device stopping too: not judged while it does not run")
    {
        for (double t = 5100.0; t <= 7000.0; t += 100.0) {
            adapter.poll(t); // neither calls back
        }
        CHECK(adapter.status().cue_device_open);
        run(adapter, 7100.0, 7400.0, 32);
        CHECK(adapter.status().cue_device_open);
    }
    SECTION("callbacks stop while the main device runs")
    {
        run(adapter, 5100.0, 5500.0, 0);
        CHECK(adapter.status().cue_device_open);
        run(adapter, 5600.0, 5600.0, 0);
        s = adapter.status();
        CHECK_FALSE(s.cue_device_open);
        CHECK(s.cue_problem == "CUE device not running: Headphones. Cued tracks are on MAIN.");
        CHECK(engine.cue_output() == Engine::cue_output_none);
        CHECK(log.has("cue device: not running: no callback for 600 ms after 51 callbacks"));
        CHECK(log.count("trying its default buffer") == 0); // it ran: not the buffer
        CHECK(log.has("cue device: closed \"Headphones\" (CUE device not running: Headphones) after 51 callbacks"));
    }
    SECTION("closing logs the counters")
    {
        adapter.close();
        CHECK(log.has("cue device: closed \"Headphones\" (the main device closed) after 51 callbacks, 1632 frames"));
    }
}

TEST_CASE("CUE device retried at its default buffer: both callbacks under the audio-thread guard",
          "[platform][device][cue][realtime][rt-guard]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::test::ViolationLog violations;
    {
        EngineConfig config;
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &violations;
        Engine engine(config);
        engine.publish(pun::platform::make_test_tone_snapshot());
        REQUIRE(engine.set_track_cue(0, true));
        FakeDrivers drivers;
        FakeDeviceOptions picky;
        picky.runs_only_at_default_buffer = true;
        drivers.specs = {{pun::platform::wasapi_shared_type_name, {"Speakers", "Headphones"}, false, {},
                          {{"Headphones", picky}}}};
        AudioDeviceAdapter adapter(engine, drivers.options());
        REQUIRE(adapter.open() == "");
        REQUIRE(adapter.set_cue_device(pun::platform::wasapi_shared_type_name, "Headphones") == "");
        for (int i = 0; i < 200; ++i) {
            if (i % 7 == 0) {
                (void)engine.push_command(Command::make_note_on(static_cast<std::uint8_t>(48 + i % 24), 0.7f, 0));
            }
            (void)main_device(adapter).process(128, 0.25f);
            if (auto* cue = dynamic_cast<FakeAudioDevice*>(adapter.cue_device())) {
                (void)cue->process(i % 3 == 0 ? 96 : 128);
            }
            adapter.poll(50.0 * i);
            drain(engine);
        }
        CHECK(adapter.status().cue_device_buffer == 128); // retried
        CHECK(adapter.status().cue_callbacks > 100);
    }
    CHECK(violations.total() == 0);
}
