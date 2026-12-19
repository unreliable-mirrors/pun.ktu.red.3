// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// One running app on Windows (issue #365, ADR 0371): a later start hands its
// set file to the running one through a named pipe and waits for the answer.
// Windows only (tests/CMakeLists.txt). Each test has groups of its own, so
// none meets another test or the player's app.

#include <pun/platform/instance_pipe.hpp>
#include <pun/ui/launch.hpp>

#include "support/temp_path.hpp"

#include <juce_core/juce_core.h>

#include <catch2/catch_test_macros.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using pun::platform::HandedOver;
using pun::platform::InstancePipe;
using Result = InstancePipe::Result;

namespace {

std::string own_group() { return "pun-test-" + pun::test::unique_temp_path("pipe").filename().string(); }

// What the running app got: taken at once, as its message thread would.
class Inbox {
public:
    InstancePipe::Handler handler()
    {
        return [this](const std::shared_ptr<HandedOver>& handed) {
            const bool ok = handed->take();
            const std::lock_guard lock(mutex_);
            paths_.push_back(ok ? handed->path() : "(gave up)");
            changed_.notify_all();
        };
    }
    std::vector<std::string> wait_for(std::size_t count)
    {
        std::unique_lock lock(mutex_);
        (void)changed_.wait_for(lock, 10s, [&] { return paths_.size() >= count; });
        return paths_;
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::vector<std::string> paths_;
};

} // namespace

TEST_CASE("instance pipe: a later start hands its set to the running app", "[platform][instance]")
{
    const std::string group = own_group();
    Inbox inbox;
    InstancePipe running(group);
    REQUIRE(running.start("C:\\not\\sent.punk3") == Result::first); // the first keeps its own
    running.listen(inbox.handler());

    const std::vector<std::string> sent{
        "C:\\sets\\gig.punk3",
        "", // to the front
        "C:\\My S\xC3\xA4tze\\Fr\xC3\xBChling \xE2\x99\xAB.punk3", // spaces, accents
        "\\\\server\\share\\gig.punk3",
        "C:\\" + std::string(30000, 'x'),
    };
    for (const auto& path : sent) {
        CHECK(InstancePipe(group).start(path) == Result::handed_over);
    }
    CHECK(inbox.wait_for(sent.size()) == sent);
}

TEST_CASE("instance pipe: a start before the running app listens waits for it", "[platform][instance]")
{
    const std::string group = own_group();
    InstancePipe running(group);
    REQUIRE(running.start("") == Result::first);
    Inbox inbox;
    std::thread begins([&] {
        std::this_thread::sleep_for(300ms); // still starting
        running.listen(inbox.handler());
    });
    CHECK(InstancePipe(group).start("C:\\early.punk3") == Result::handed_over);
    begins.join();
    CHECK(inbox.wait_for(1) == std::vector<std::string>{"C:\\early.punk3"});
}

TEST_CASE("instance pipe: many starts at once, none is lost", "[platform][instance]")
{
    const std::string group = own_group();
    InstancePipe running(group);
    REQUIRE(running.start("") == Result::first);
    constexpr std::size_t count = 12;
    std::vector<Result> results(count, Result::unavailable);
    std::vector<std::thread> starts;
    for (std::size_t i = 0; i < count; ++i) {
        starts.emplace_back([&, i] { results[i] = InstancePipe(group).start("C:\\" + std::to_string(i) + ".punk3"); });
    }
    std::this_thread::sleep_for(50ms);
    Inbox inbox;
    running.listen(inbox.handler());
    for (auto& s : starts) {
        s.join();
    }
    CHECK(results == std::vector<Result>(count, Result::handed_over));
    auto got = inbox.wait_for(count);
    std::vector<std::string> expected;
    for (std::size_t i = 0; i < count; ++i) {
        expected.push_back("C:\\" + std::to_string(i) + ".punk3");
    }
    std::sort(got.begin(), got.end());
    std::sort(expected.begin(), expected.end());
    CHECK(got == expected);
}

TEST_CASE("instance pipe: the group ends with its running app", "[platform][instance]")
{
    const std::string group = own_group();
    auto running = std::make_unique<InstancePipe>(group);
    REQUIRE(running->start("") == Result::first);
    SECTION("that listened")
    {
        Inbox inbox;
        running->listen(inbox.handler());
        running.reset();
        CHECK(InstancePipe(group).start("C:\\a.punk3") == Result::first);
    }
    SECTION("that quits while a start waits for it: that one is the first")
    {
        std::thread quits([&] {
            std::this_thread::sleep_for(150ms);
            running.reset();
        });
        InstancePipe later(group);
        CHECK(later.start("C:\\a.punk3") == Result::first);
        quits.join();
    }
    SECTION("that quits with a set it didn't take")
    {
        std::mutex mutex;
        std::condition_variable changed;
        std::shared_ptr<HandedOver> kept;
        running->listen([&](std::shared_ptr<HandedOver> handed) {
            const std::lock_guard lock(mutex);
            kept = std::move(handed);
            changed.notify_all();
        });
        std::thread quits([&] {
            std::unique_lock lock(mutex);
            (void)changed.wait_for(lock, 10s, [&] { return kept != nullptr; });
            lock.unlock();
            running.reset();
            kept.reset(); // dropped, as the app's message queue does
        });
        InstancePipe later(group);
        CHECK(later.start("C:\\a.punk3") == Result::first);
        quits.join();
    }
}

TEST_CASE("instance pipe: an app that doesn't answer in time doesn't open it later", "[platform][instance]")
{
    const std::string group = own_group();
    InstancePipe running(group);
    REQUIRE(running.start("") == Result::first);

    const auto before = std::chrono::steady_clock::now();
    CHECK(InstancePipe(group).start("C:\\late.punk3", 200ms) == Result::no_answer);
    CHECK(std::chrono::steady_clock::now() - before >= 200ms);

    // It reads, but its message thread comes round too late.
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::shared_ptr<HandedOver>> handed;
    running.listen([&](std::shared_ptr<HandedOver> h) {
        const std::lock_guard lock(mutex);
        handed.push_back(std::move(h));
        changed.notify_all();
    });
    // Under load the running app's thread may not have its next end ready
    // within 300 ms: that start never connects (no_answer too) and nothing
    // reaches the app. Try again until one does (issue #378); every start
    // answers no_answer, and nothing that reached the app can be taken late.
    std::unique_lock lock(mutex);
    const auto reached = [&] { return !handed.empty() && handed.back()->path() == "C:\\later.punk3"; };
    const auto give_up = std::chrono::steady_clock::now() + 20s;
    while (!reached() && std::chrono::steady_clock::now() < give_up) {
        lock.unlock();
        CHECK(InstancePipe(group).start("C:\\later.punk3", 300ms) == Result::no_answer);
        lock.lock();
        (void)changed.wait_for(lock, 2s, reached);
    }
    REQUIRE(reached());
    for (const auto& h : handed) {
        CHECK_FALSE(h->take());
    }
}

TEST_CASE("instance pipe: ids are apart, whatever is in them", "[platform][instance]")
{
    const std::string group = own_group();
    std::vector<std::unique_ptr<InstancePipe>> apps;
    for (const char* id : {"", "-a", "-a/b", "-a_b", "-../x", "-\xC3\xA4"}) {
        apps.push_back(std::make_unique<InstancePipe>(group + id));
        CHECK(apps.back()->start("") == Result::first);
    }
    Inbox a;
    apps[1]->listen(a.handler());
    CHECK(InstancePipe(group + "-a").start("C:\\a.punk3") == Result::handed_over);
    CHECK(InstancePipe(group).start("C:\\b.punk3", 100ms) == Result::no_answer);
    CHECK(a.wait_for(1) == std::vector<std::string>{"C:\\a.punk3"});
}

TEST_CASE("instance pipe: anything but an absolute path is dropped", "[platform][instance]")
{
    const std::string group = own_group();
    InstancePipe running(group);
    REQUIRE(running.start("") == Result::first);
    Inbox inbox;
    running.listen(inbox.handler());
    CHECK(InstancePipe(group).start("--demo-change", 100ms) == Result::no_answer);
    CHECK(InstancePipe(group).start("gig.punk3", 100ms) == Result::no_answer);
    CHECK(InstancePipe(group).start("C:\\\xFF\xFE.punk3", 100ms) == Result::no_answer); // not UTF-8
    CHECK(InstancePipe(group).start("C:\\" + std::string(200'000, 'x'), 100ms) == Result::no_answer);
    CHECK(InstancePipe(group).start("C:\\a.punk3") == Result::handed_over);
    CHECK(inbox.wait_for(1) == std::vector<std::string>{"C:\\a.punk3"});
}

TEST_CASE("instance pipe: versions up to 3.0.2 and this one don't both run", "[platform][instance]")
{
    const std::string group = own_group();
    juce::InterProcessLock old(juce::String(group) + "-instance");
    REQUIRE(old.enter(0));
    CHECK(InstancePipe(group).start("C:\\a.punk3", 100ms) == Result::no_answer);
    old.exit();
    InstancePipe running(group);
    CHECK(running.start("") == Result::first);
    CHECK_FALSE(old.enter(0));
}

TEST_CASE("instance pipe: the running app may be in its start for seconds", "[platform][instance]")
{
    // The set waits for the app's message thread; a path is read as the
    // command line's argument is.
    const std::string group = own_group();
    Inbox inbox;
    InstancePipe running(group);
    REQUIRE(running.start("") == Result::first);
    running.listen([&](const std::shared_ptr<HandedOver>& handed) {
        std::this_thread::sleep_for(400ms);
        inbox.handler()(handed);
    });
    const auto launch = pun::ui::parse_launch(std::vector<std::string>{"My sets\\Gig 1.punk3"}, "C:\\music");
    const auto u8 = launch.set_file.u8string();
    REQUIRE(InstancePipe(group).start(std::string(u8.begin(), u8.end())) == Result::handed_over);
    const auto got = inbox.wait_for(1);
    REQUIRE(got.size() == 1);
    CHECK(pun::ui::parse_launch(std::vector<std::string>{got[0]}, "D:\\elsewhere").set_file
          == fs::path("C:\\music\\My sets\\Gig 1.punk3"));
}
