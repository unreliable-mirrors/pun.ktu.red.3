// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// One running app on Linux (issue #345, ADR 0371): a later start hands its
// set file to the running one through a socket in a private folder. Linux
// only (tests/CMakeLists.txt).

#include <pun/platform/instance_socket.hpp>
#include <pun/ui/launch.hpp>

#include "support/temp_path.hpp"

#include <catch2/catch_test_macros.hpp>

#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using pun::platform::HandedOver;
using pun::platform::InstanceSocket;
using Result = InstanceSocket::Result;

namespace {

// A folder of its own for one test, only this user's.
struct Folder {
    fs::path path = pun::test::unique_temp_path("sock");
    Folder()
    {
        fs::create_directory(path);
        fs::permissions(path, fs::perms::owner_all);
    }
    ~Folder()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;

    [[nodiscard]] std::vector<fs::path> list() const { return {path}; }
};

// What the running app got: taken at once, as its message thread would.
class Inbox {
public:
    InstanceSocket::Handler handler()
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

// A socket somebody listened on once, as a crash leaves it.
void leave_stale_socket(const fs::path& path)
{
    const int s = ::socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    const std::string name = path.string();
    REQUIRE(name.size() < sizeof(a.sun_path));
    std::copy(name.begin(), name.end(), a.sun_path);
    REQUIRE(::bind(s, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) == 0);
    REQUIRE(::listen(s, 1) == 0);
    ::close(s);
    REQUIRE(fs::is_socket(path));
}

} // namespace

TEST_CASE("instance socket: a later start hands its set to the running app", "[platform][instance]")
{
    const Folder folder;
    Inbox inbox;
    InstanceSocket running("pun.ktu.red.3", folder.list());
    REQUIRE(running.start("/not/sent.punk3") == Result::first); // the first keeps its own
    running.listen(inbox.handler());

    const std::vector<std::string> sent{
        "/home/me/gig.punk3",
        "",                                                        // to the front
        "/home/me/My S\xC3\xA4tze/Fr\xC3\xBChling \xE2\x99\xAB.punk3", // spaces, accents
        "/home/me/a \"quoted\" $set\nwith a line.punk3",           // anything a file may be called
        "/not-utf8/\xFF\xFE.punk3",
        std::string(4000, '/'),
    };
    for (const auto& path : sent) {
        InstanceSocket later("pun.ktu.red.3", folder.list());
        CHECK(later.start(path) == Result::handed_over);
    }
    CHECK(inbox.wait_for(sent.size()) == sent);
}

TEST_CASE("instance socket: only this user can open what it leaves", "[platform][instance]")
{
    const Folder folder;
    {
        InstanceSocket running("g", folder.list());
        REQUIRE(running.start("") == Result::first);
        for (const char* name : {"g.lock", "g.sock"}) {
            const auto perms = fs::status(folder.path / name).permissions();
            CHECK((perms & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none);
        }
    }
    CHECK_FALSE(fs::exists(folder.path / "g.sock"));
}

TEST_CASE("instance socket: the group ends with its running app", "[platform][instance]")
{
    const Folder folder;
    auto running = std::make_unique<InstanceSocket>("g", folder.list());
    REQUIRE(running->start("") == Result::first);
    running.reset();
    InstanceSocket next("g", folder.list());
    CHECK(next.start("/a.punk3") == Result::first);
}

TEST_CASE("instance socket: a start while the running app quits is the first", "[platform][instance]")
{
    const Folder folder;
    auto running = std::make_unique<InstanceSocket>("g", folder.list());
    REQUIRE(running->start("") == Result::first); // quits before it listens
    std::thread quits([&] {
        std::this_thread::sleep_for(150ms);
        running.reset();
    });
    InstanceSocket later("g", folder.list());
    CHECK(later.start("/a.punk3", 10s) == Result::first);
    quits.join();
}

TEST_CASE("instance socket: a stale socket and lock file don't matter", "[platform][instance]")
{
    const Folder folder;
    leave_stale_socket(folder.path / "g.sock");
    { std::ofstream(folder.path / "g.lock") << "left"; }
    InstanceSocket first("g", folder.list());
    REQUIRE(first.start("") == Result::first);
    Inbox inbox;
    first.listen(inbox.handler());
    InstanceSocket later("g", folder.list());
    CHECK(later.start("/a.punk3") == Result::handed_over);
}

TEST_CASE("instance socket: a killed app leaves the place free", "[platform][instance]")
{
    const Folder folder;
    int ready[2] = {};
    REQUIRE(::pipe(ready) == 0);
    const pid_t child = ::fork();
    REQUIRE(child >= 0);
    if (child == 0) {
        InstanceSocket running("g", folder.list());
        const char ok = running.start("") == Result::first ? '1' : '0';
        (void)!::write(ready[1], &ok, 1);
        for (;;) {
            ::pause();
        }
    }
    char ok = 0;
    REQUIRE(::read(ready[0], &ok, 1) == 1);
    CHECK(ok == '1');
    ::close(ready[0]);
    ::close(ready[1]);

    // Stopped, not gone: no answer, and still no second first.
    REQUIRE(::kill(child, SIGSTOP) == 0);
    CHECK(InstanceSocket("g", folder.list()).start("/a.punk3", 200ms) == Result::no_answer);

    REQUIRE(::kill(child, SIGKILL) == 0);
    REQUIRE(::waitpid(child, nullptr, 0) == child);
    CHECK(fs::is_socket(folder.path / "g.sock")); // left behind
    InstanceSocket next("g", folder.list());
    CHECK(next.start("") == Result::first);
}

TEST_CASE("instance socket: an app that doesn't answer in time doesn't open it later", "[platform][instance]")
{
    const Folder folder;
    InstanceSocket running("g", folder.list());
    REQUIRE(running.start("") == Result::first);

    const auto before = std::chrono::steady_clock::now();
    CHECK(InstanceSocket("g", folder.list()).start("/late.punk3", 200ms) == Result::no_answer);
    CHECK(std::chrono::steady_clock::now() - before >= 200ms);

    Inbox inbox;
    running.listen(inbox.handler()); // it comes round
    CHECK(InstanceSocket("g", folder.list()).start("/a.punk3") == Result::handed_over);
    CHECK(inbox.wait_for(2) == std::vector<std::string>{"(gave up)", "/a.punk3"});
}

TEST_CASE("instance socket: ids are apart, whatever is in them", "[platform][instance]")
{
    const Folder folder;
    std::vector<std::unique_ptr<InstanceSocket>> apps;
    for (const char* group : {"pun.ktu.red.3", "pun.ktu.red.3-a", "pun.ktu.red.3-a/b", "pun.ktu.red.3-a_b",
                              "pun.ktu.red.3-../x"}) {
        apps.push_back(std::make_unique<InstanceSocket>(group, folder.list()));
        CHECK(apps.back()->start("") == Result::first);
    }
    Inbox a;
    apps[1]->listen(a.handler());
    CHECK(InstanceSocket("pun.ktu.red.3-a", folder.list()).start("/a.punk3") == Result::handed_over);
    CHECK(InstanceSocket("pun.ktu.red.3", folder.list()).start("/b.punk3", 100ms) == Result::no_answer);
    CHECK(a.wait_for(1) == std::vector<std::string>{"/a.punk3"});
    for (const auto& entry : fs::recursive_directory_iterator(folder.path)) {
        CHECK(entry.path().parent_path() == folder.path); // none outside, none below
    }
}

TEST_CASE("instance socket: anything but an absolute path is dropped", "[platform][instance]")
{
    const Folder folder;
    InstanceSocket running("g", folder.list());
    REQUIRE(running.start("") == Result::first);
    Inbox inbox;
    running.listen(inbox.handler());
    CHECK(InstanceSocket("g", folder.list()).start("--demo-change", 100ms) == Result::no_answer);
    CHECK(InstanceSocket("g", folder.list()).start("gig.punk3", 100ms) == Result::no_answer);
    CHECK(InstanceSocket("g", folder.list()).start(std::string(100'000, '/'), 100ms) == Result::no_answer);
    CHECK(InstanceSocket("g", folder.list()).start("/a.punk3") == Result::handed_over);
    CHECK(inbox.wait_for(1) == std::vector<std::string>{"/a.punk3"});
}

TEST_CASE("instance socket: a folder others can open isn't used", "[platform][instance]")
{
    const Folder open_to_all;
    fs::permissions(open_to_all.path, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec);
    const Folder mine;
    const fs::path link = pun::test::unique_temp_path("sock-link");
    fs::create_directory_symlink(mine.path, link);

    CHECK(InstanceSocket("g", {open_to_all.path}).start("") == Result::unavailable);
    CHECK(InstanceSocket("g", {link}).start("") == Result::unavailable);
    CHECK(InstanceSocket("g", {"/nonexistent/folder"}).start("") == Result::unavailable);
    CHECK(InstanceSocket("g", {mine.path / std::string(120, 'n')}).start("") == Result::unavailable); // too long for a socket
    // The next one on the list is.
    InstanceSocket running("g", {open_to_all.path, mine.path});
    CHECK(running.start("") == Result::first);
    CHECK(fs::exists(mine.path / "g.sock"));
    CHECK(fs::is_empty(open_to_all.path));
    fs::remove(link);

    // The last one is made when it isn't there (/tmp/pun.ktu.red.3-<uid>).
    InstanceSocket made("g", {"/nonexistent", mine.path / "made"});
    CHECK(made.start("") == Result::first);
    CHECK(fs::exists(mine.path / "made" / "g.sock"));
}

TEST_CASE("instance socket: the folders, with XDG_RUNTIME_DIR and without", "[platform][instance]")
{
    const std::string uid = std::to_string(::geteuid());
    const std::vector<fs::path> without{"/run/user/" + uid, "/tmp/pun.ktu.red.3-" + uid};
    auto with = without;
    with.insert(with.begin(), "/some/where");

    REQUIRE(::setenv("XDG_RUNTIME_DIR", "/some/where", 1) == 0);
    CHECK(InstanceSocket::default_folders() == with);
    REQUIRE(::setenv("XDG_RUNTIME_DIR", "relative", 1) == 0);
    CHECK(InstanceSocket::default_folders() == without);
    REQUIRE(::unsetenv("XDG_RUNTIME_DIR") == 0);
    CHECK(InstanceSocket::default_folders() == without);
}

TEST_CASE("instance socket: a relative path is the later start's folder's", "[platform][instance]")
{
    const Folder folder;
    const fs::path set = folder.path / "S\xC3\xA4tze \"live\"" / "Gig 1.punk3";
    fs::create_directory(set.parent_path());
    { std::ofstream(set) << "x"; }

    Inbox inbox;
    InstanceSocket running("g", folder.list());
    REQUIRE(running.start("") == Result::first);
    running.listen(inbox.handler());

    const auto launch = pun::ui::parse_launch(std::vector<std::string>{"./Gig 1.punk3"}, set.parent_path());
    REQUIRE(InstanceSocket("g", folder.list()).start(launch.set_file.string()) == Result::handed_over);
    const auto got = inbox.wait_for(1);
    REQUIRE(got.size() == 1);
    // As the running app reads it: an argument, from wherever it is.
    const auto received = pun::ui::parse_launch(std::vector<std::string>{got[0]}, "/elsewhere");
    CHECK(received.set_file == set);
    CHECK_FALSE(received.set_file_missing);
}
