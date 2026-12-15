// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// The audio thread's real-time priority on Linux (issue #267, ADR 0311,
// 0315): the check on the first callback after a start, with the OS and the
// probe injected (no audio device, any host), the notice's text and saying
// it once. Platform test: links JUCE.

#include "support/fake_audio_device.hpp"
#include "support/realtime_stress.hpp"

#include <pun/engine/engine.hpp>
#include <pun/platform/audio_device_adapter.hpp>
#include <pun/platform/rt_priority.hpp>
#include <pun/platform/test_tone.hpp>

#include <catch2/catch_test_macros.hpp>

#include <juce_events/juce_events.h>

#include <optional>

using pun::engine::Engine;
using pun::engine::EngineConfig;
using pun::platform::AudioDeviceAdapter;
using pun::platform::Os;
using pun::platform::RtCheck;
using pun::platform::RtNotice;
using pun::platform::ThreadSchedule;
namespace sched = pun::platform::sched;

namespace {

// A thread the kernel schedules as `schedule`; a request makes it SCHED_FIFO
// at that priority when `grant` is set.
struct FakeScheduler {
    ThreadSchedule schedule{true, sched::other, 0};
    bool grant = false;
    std::optional<int> limit = 0;
    int reads = 0;
    int requests = 0;
    int limit_reads = 0;
    int last_request = 0;

    pun::platform::RtPriorityProbe probe(Os os)
    {
        pun::platform::RtPriorityProbe p;
        p.os = os;
        p.read = [this] {
            ++reads;
            return schedule;
        };
        p.request = [this](int priority) {
            ++requests;
            last_request = priority;
            if (grant) {
                schedule = {true, sched::fifo, priority};
            }
            return grant;
        };
        p.limit = [this] {
            ++limit_reads;
            return limit;
        };
        return p;
    }
};

AudioDeviceAdapter::Options alsa_options(pun::platform::RtPriorityProbe probe, const juce::String& type = "ALSA")
{
    AudioDeviceAdapter::Options o;
    o.device_types = [type](juce::OwnedArray<juce::AudioIODeviceType>& list) {
        list.add(new pun::test::FakeDeviceType(type, {"hw:0"}));
    };
    o.cue_device_types = {};
    o.rt_probe = std::move(probe);
    return o;
}

pun::test::FakeAudioDevice& fake_device(AudioDeviceAdapter& adapter)
{
    auto* device = dynamic_cast<pun::test::FakeAudioDevice*>(adapter.manager().getCurrentAudioDevice());
    REQUIRE(device != nullptr);
    return *device;
}

RtCheck refused(int asked = 50)
{
    return {{true, sched::other, 0}, true, false, asked};
}

} // namespace

TEST_CASE("RT priority: FIFO, RR and DEADLINE are real-time; a check packs into one word and back",
          "[platform][rt-priority]")
{
    CHECK(ThreadSchedule{true, sched::fifo, 50}.realtime());
    CHECK(ThreadSchedule{true, sched::rr, 10}.realtime());
    CHECK(ThreadSchedule{true, sched::deadline, 0}.realtime());
    CHECK_FALSE(ThreadSchedule{true, sched::other, 0}.realtime());
    CHECK_FALSE(ThreadSchedule{true, sched::batch, 0}.realtime());
    CHECK_FALSE(ThreadSchedule{true, sched::idle, 0}.realtime());
    CHECK_FALSE(ThreadSchedule{false, sched::fifo, 50}.realtime()); // not read: not known to be
    CHECK(juce::String(pun::platform::sched_policy_name(sched::other)) == "SCHED_OTHER");
    CHECK(juce::String(pun::platform::sched_policy_name(sched::fifo)) == "SCHED_FIFO");
    CHECK(juce::String(pun::platform::sched_policy_name(42)) == "SCHED_?");

    for (const RtCheck& c : {RtCheck{}, refused(), RtCheck{{true, sched::fifo, 99}, true, true, 99},
                             RtCheck{{true, sched::rr, 70}, false, false, 0}}) {
        const auto packed = pun::platform::pack_rt_check(0x8765'4321u, c);
        CHECK(pun::platform::rt_check_start(packed) == 0x8765'4321u);
        CHECK(pun::platform::unpack_rt_check(packed) == c);
    }
    // Every start differs from the next, also with the same result.
    CHECK(pun::platform::pack_rt_check(1, refused()) != pun::platform::pack_rt_check(2, refused()));
}

TEST_CASE("RT priority: the adapter asks for JUCE's default priority, within RLIMIT_RTPRIO", "[platform][rt-priority]")
{
    CHECK(pun::platform::realtime_request_priority(std::nullopt) == 50);
    CHECK(pun::platform::realtime_request_priority(0) == 50); // root may still get it
    CHECK(pun::platform::realtime_request_priority(20) == 20);
    CHECK(pun::platform::realtime_request_priority(95) == 50);
    CHECK(pun::platform::realtime_request_priority(99) == 50); // unlimited
}

TEST_CASE("RT priority: the notice says nothing on Windows and macOS, or before the thread was read",
          "[platform][rt-priority]")
{
    for (const auto os : {Os::windows, Os::macos}) {
        CHECK(pun::platform::rt_notice(os, refused(), 0, "ALSA") == RtNotice{});
    }
    CHECK(pun::platform::rt_notice(Os::gnu_linux, RtCheck{}, 0, "ALSA") == RtNotice{});
}

TEST_CASE("RT priority: on Linux a real-time thread gets a yes and a log line, no problem", "[platform][rt-priority]")
{
    const auto asked = pun::platform::rt_notice(Os::gnu_linux, {{true, sched::fifo, 50}, true, true, 50}, 95, "ALSA");
    CHECK(asked.known);
    CHECK_FALSE(asked.problem);
    CHECK(asked.summary == "yes (SCHED_FIFO 50)");
    CHECK(asked.log == "audio thread: real-time priority, SCHED_FIFO 50 (asked for; RLIMIT_RTPRIO 95)");
    CHECK(asked.fix.isEmpty());
    CHECK(asked.bar.isEmpty());

    // JACK's thread comes real-time from the server: nothing asked.
    const auto jack = pun::platform::rt_notice(Os::gnu_linux, {{true, sched::fifo, 70}, false, false, 0},
                                               std::nullopt, "JACK");
    CHECK(jack.log == "audio thread: real-time priority, SCHED_FIFO 70 (RLIMIT_RTPRIO unknown)");
}

TEST_CASE("RT priority: on Linux a thread without it gets the problem, the usual fix and a bar message",
          "[platform][rt-priority]")
{
    const auto n = pun::platform::rt_notice(Os::gnu_linux, refused(), 0, "ALSA");
    CHECK(n.known);
    CHECK(n.problem);
    CHECK(n.summary == "NO (SCHED_OTHER)");
    CHECK(n.fix
          == "The audio thread runs without real-time priority, so other programs can delay it: clicks under load. "
             "Fix: give the audio group real-time limits and join it: sudo usermod -aG audio $USER, and "
             "/etc/security/limits.d/audio.conf with the lines \"@audio - rtprio 95\" and \"@audio - memlock "
             "unlimited\"; then log out and in again. Or play through JACK (PipeWire's JACK gets real-time priority "
             "through rtkit).");
    CHECK(n.log
          == "audio thread: NO real-time priority, SCHED_OTHER (asked for SCHED_FIFO 50: refused; RLIMIT_RTPRIO 0). "
                 + n.fix);
    CHECK(n.bar == "NO REAL-TIME PRIORITY: SEE UTILITY WINDOW");

    // Under JACK the fix is the server's.
    const auto jack = pun::platform::rt_notice(Os::gnu_linux, {{true, sched::other, 0}, false, false, 0}, 0, "JACK");
    CHECK(jack.problem);
    CHECK(jack.fix.startsWith("The JACK server's audio thread runs without real-time priority"));
    CHECK(jack.fix.contains("jackd -R"));
    CHECK(jack.fix.contains("rtkit"));
    CHECK(jack.fix.contains("@audio - rtprio 95"));
    CHECK(jack.fix.contains("@audio - memlock unlimited"));
    CHECK(jack.log == "audio thread: NO real-time priority, SCHED_OTHER (RLIMIT_RTPRIO 0). " + jack.fix);
}

TEST_CASE("RT priority: --demo-rt-warning's notice is Linux's refused ALSA one, on any platform", "[platform][rt-priority]")
{
    const auto demo = pun::platform::demo_rt_notice();
    CHECK(demo == pun::platform::rt_notice(Os::gnu_linux, refused(), 0, "ALSA"));
    CHECK(demo.problem);
    CHECK(demo.bar == "NO REAL-TIME PRIORITY: SEE UTILITY WINDOW");
}

TEST_CASE("RT priority: the log line is said once per change, the bar message once per session",
          "[platform][rt-priority]")
{
    pun::platform::RtNoticeWatch watch;
    CHECK(watch.log_line(RtNotice{}).isEmpty()); // nothing known (Windows, macOS)
    CHECK(watch.bar_message(RtNotice{}).isEmpty());

    const auto no = pun::platform::rt_notice(Os::gnu_linux, refused(), 0, "ALSA");
    CHECK(watch.log_line(no) == no.log);
    CHECK(watch.bar_message(no) == "NO REAL-TIME PRIORITY: SEE UTILITY WINDOW");
    CHECK(watch.log_line(no).isEmpty()); // a restart that found the same
    CHECK(watch.bar_message(no).isEmpty());

    const auto yes = pun::platform::rt_notice(Os::gnu_linux, {{true, sched::fifo, 70}, false, false, 0}, 0, "JACK");
    CHECK(watch.log_line(yes) == yes.log); // another device: its line
    CHECK(watch.log_line(no) == no.log);   // back: said again in the log ...
    CHECK(watch.bar_message(no).isEmpty()); // ... not on the bar
}

TEST_CASE("RT priority: on Linux the first callback after a start reads the thread, asks for SCHED_FIFO once if it "
          "isn't, and the status says what it got",
          "[platform][rt-priority][device]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeScheduler kernel;
    kernel.limit = 0; // no audio group limits: refused
    AudioDeviceAdapter adapter(engine, alsa_options(kernel.probe(Os::gnu_linux)));
    REQUIRE(adapter.open() == "");
    CHECK(kernel.reads == 0); // not before a callback
    adapter.poll(0.0);
    CHECK_FALSE(adapter.status().rt_priority.known);

    (void)fake_device(adapter).process(128);
    CHECK(kernel.reads == 1);
    CHECK(kernel.requests == 1);
    CHECK(kernel.last_request == 50);
    (void)fake_device(adapter).process(128); // later callbacks: nothing
    (void)fake_device(adapter).process(128);
    CHECK(kernel.reads == 1);
    CHECK(kernel.requests == 1);

    adapter.poll(10.0);
    auto s = adapter.status();
    CHECK(s.rt_priority.known);
    CHECK(s.rt_priority.problem);
    CHECK(s.rt_priority.summary == "NO (SCHED_OTHER)");
    CHECK(s.rt_priority.log.startsWith(
        "audio thread: NO real-time priority, SCHED_OTHER (asked for SCHED_FIFO 50: refused; RLIMIT_RTPRIO 0). "));

    // A restart (JUCE's ALSA device runs a new thread): checked again. With
    // the limits in place the kernel says yes.
    kernel.limit = 95;
    kernel.grant = true;
    REQUIRE(adapter.manager().setAudioDeviceSetup(
                [&] {
                    auto setup = adapter.manager().getAudioDeviceSetup();
                    setup.bufferSize = 256;
                    return setup;
                }(),
                true)
            == "");
    (void)fake_device(adapter).process(256);
    CHECK(kernel.requests == 2);
    CHECK(kernel.reads == 3); // before and after asking
    adapter.poll(20.0);
    s = adapter.status();
    CHECK_FALSE(s.rt_priority.problem);
    CHECK(s.rt_priority.summary == "yes (SCHED_FIFO 50)");
    CHECK(s.rt_priority.log == "audio thread: real-time priority, SCHED_FIFO 50 (asked for; RLIMIT_RTPRIO 95)");
}

TEST_CASE("RT priority: on Android the thread is said as Android gave it, with no Linux fix and no bar message",
          "[platform][rt-priority]")
{
    const auto yes = pun::platform::rt_notice(Os::android, {{true, sched::fifo, 2}, false, false, 0}, std::nullopt,
                                              "Android Oboe");
    CHECK(yes.known);
    CHECK_FALSE(yes.problem);
    CHECK(yes.summary == "yes (SCHED_FIFO 2)");
    CHECK(yes.log == "audio thread: real-time priority, SCHED_FIFO 2 (Android's, for the stream)");
    CHECK(yes.fix.isEmpty());
    CHECK(yes.bar.isEmpty());

    const auto no = pun::platform::rt_notice(Os::android, {{true, sched::other, 0}, false, false, 0}, std::nullopt,
                                             "Android Oboe");
    CHECK(no.known);
    CHECK(no.problem);
    CHECK(no.summary == "NO (SCHED_OTHER)");
    CHECK(no.fix
          == "The audio thread runs without real-time priority (Android gives it to low-latency audio streams, and "
             "this stream didn't get it), so other apps can delay it: clicks under load. A larger buffer leaves more "
             "room.");
    CHECK(no.log == "audio thread: NO real-time priority, SCHED_OTHER. " + no.fix);
    CHECK(no.bar.isEmpty());
    for (const auto& text : {no.fix, no.log}) {
        CHECK_FALSE(text.contains("usermod"));
        CHECK_FALSE(text.contains("limits.d"));
        CHECK_FALSE(text.contains("JACK"));
        CHECK_FALSE(text.contains("RLIMIT"));
    }

    pun::platform::RtNoticeWatch watch;
    CHECK(watch.log_line(no) == no.log);
    CHECK(watch.bar_message(no).isEmpty()); // nothing for the player to fix

    CHECK(pun::platform::rt_notice(Os::android, RtCheck{}, std::nullopt, "Android Oboe") == RtNotice{});
}

TEST_CASE("RT priority: on Android the first callback after a start reads the thread and never asks",
          "[platform][rt-priority][device]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeScheduler kernel;
    kernel.grant = true; // would be granted: still not asked
    AudioDeviceAdapter adapter(engine, alsa_options(kernel.probe(Os::android), "Android Oboe"));
    REQUIRE(adapter.open() == "");
    (void)fake_device(adapter).process(128);
    (void)fake_device(adapter).process(128);
    adapter.poll(0.0);
    CHECK(kernel.reads == 1);
    CHECK(kernel.requests == 0);
    CHECK(kernel.limit_reads == 0);
    auto s = adapter.status();
    CHECK(s.rt_priority.problem);
    CHECK(s.rt_priority.summary == "NO (SCHED_OTHER)");
    CHECK(s.rt_priority.bar.isEmpty());

    kernel.schedule = {true, sched::fifo, 2}; // a restart on a low-latency stream
    REQUIRE(adapter.manager().setAudioDeviceSetup(
                [&] {
                    auto setup = adapter.manager().getAudioDeviceSetup();
                    setup.bufferSize = 256;
                    return setup;
                }(),
                true)
            == "");
    (void)fake_device(adapter).process(256);
    adapter.poll(10.0);
    CHECK(kernel.reads == 2);
    CHECK(kernel.requests == 0);
    s = adapter.status();
    CHECK_FALSE(s.rt_priority.problem);
    CHECK(s.rt_priority.summary == "yes (SCHED_FIFO 2)");
}

TEST_CASE("RT priority: a thread that is real-time already is not asked again", "[platform][rt-priority][device]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeScheduler kernel;
    kernel.schedule = {true, sched::fifo, 70}; // JACK's thread
    AudioDeviceAdapter adapter(engine, alsa_options(kernel.probe(Os::gnu_linux), "JACK"));
    REQUIRE(adapter.open() == "");
    (void)fake_device(adapter).process(128);
    adapter.poll(0.0);
    CHECK(kernel.requests == 0);
    CHECK(adapter.status().rt_priority.summary == "yes (SCHED_FIFO 70)");
    CHECK_FALSE(adapter.status().rt_priority.problem);
}

TEST_CASE("RT priority: the change reaches on_change once", "[platform][rt-priority][device]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    Engine engine;
    FakeScheduler kernel;
    AudioDeviceAdapter adapter(engine, alsa_options(kernel.probe(Os::gnu_linux)));
    REQUIRE(adapter.open() == "");
    int changes = 0;
    adapter.on_change = [&changes] { ++changes; };
    adapter.poll(0.0);
    (void)fake_device(adapter).process(128);
    adapter.poll(10.0);
    CHECK(changes == 1);
    (void)fake_device(adapter).process(128);
    adapter.poll(20.0);
    CHECK(changes == 1);
}

TEST_CASE("RT priority: on Windows and macOS nothing is read, asked or said", "[platform][rt-priority][device]")
{
    for (const auto os : {Os::windows, Os::macos}) {
        juce::ScopedJuceInitialiser_GUI juce_init;
        Engine engine;
        FakeScheduler kernel;
        AudioDeviceAdapter adapter(engine, alsa_options(kernel.probe(os)));
        REQUIRE(adapter.open() == "");
        (void)fake_device(adapter).process(128);
        adapter.poll(0.0);
        CHECK(kernel.reads == 0);
        CHECK(kernel.requests == 0);
        CHECK(kernel.limit_reads == 0);
        CHECK(adapter.status().rt_priority == RtNotice{});
    }
}

TEST_CASE("RT priority: the real probe reads the thread on Linux only", "[platform][rt-priority]")
{
    const auto s = pun::platform::read_thread_schedule();
    if constexpr (pun::platform::this_os() == Os::gnu_linux || pun::platform::this_os() == Os::android) {
        CHECK(s.known);
        CHECK(pun::platform::rtprio_limit().has_value());
    } else {
        CHECK(s == ThreadSchedule{});
        CHECK_FALSE(pun::platform::rtprio_limit().has_value());
        CHECK_FALSE(pun::platform::request_realtime(50));
    }
}

TEST_CASE("RT priority: the check runs under the audio-thread guard without violations",
          "[platform][rt-priority][realtime][rt-guard]")
{
    juce::ScopedJuceInitialiser_GUI juce_init;
    pun::test::ViolationLog log;
    {
        EngineConfig config;
        config.violation_handler = &pun::test::ViolationLog::record;
        config.violation_context = &log;
        Engine engine(config);
        engine.publish(pun::platform::make_test_tone_snapshot());
        // The real reads, as on Linux (elsewhere they return at once), and
        // the injected probe. The real request is left out: run as root it
        // would make the test's thread SCHED_FIFO.
        pun::platform::RtPriorityProbe real;
        real.os = Os::gnu_linux;
        real.request = [](int) { return false; };
        FakeScheduler kernel;
        kernel.grant = true;
        for (auto probe : {real, kernel.probe(Os::gnu_linux)}) {
            AudioDeviceAdapter adapter(engine, alsa_options(std::move(probe)));
            REQUIRE(adapter.open() == "");
            for (int i = 0; i < 20; ++i) {
                (void)fake_device(adapter).process(128, 0.25f);
            }
            adapter.poll(0.0);
            pun::engine::Event e{};
            while (engine.pop_event(e)) {
            }
        }
    }
    CHECK(log.total() == 0);
}
