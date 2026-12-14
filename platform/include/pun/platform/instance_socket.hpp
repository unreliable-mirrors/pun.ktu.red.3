// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// One running app on Linux (issue #345, ADR 0371): the first start holds a
// lock and listens on a Unix socket; a later start hands its set file to it.
// (JUCE's message between two apps does nothing on Linux. Built on desktop Linux
// only: Windows has instance_pipe.hpp, macOS uses JUCE's.)
//
// - Where: $XDG_RUNTIME_DIR, else /run/user/<uid>, else /tmp/pun.ktu.red.3-<uid>
//   (made, only for this user). A folder counts only if it is this user's and
//   nobody else can open it, so no other user reaches the socket or takes its
//   name. The files: <group>.lock and <group>.sock.
// - The lock is the kernel's (flock): it goes with the process, however that
//   ends. A socket file left by a crash is replaced by the next first start.
// - A message is one absolute path, as the file system has it (it may hold
//   spaces, quotes, any bytes but 0), or nothing ("come to the front"), and a
//   0 at the end. The running app answers one byte when its message thread
//   takes it; until then the later start waits, at most its time-out. One
//   that gave up is gone, and its message is dropped, so a set never opens
//   after the player was told it couldn't.
//
// No JUCE here, and nothing of it on the audio thread: the socket has its own
// thread, which only reads and passes on.

#if !defined(__linux__) || defined(__ANDROID__)
#error "instance_socket.hpp is for desktop Linux"
#endif

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace pun::platform {

// A file descriptor, closed with its owner.
class UniqueFd {
public:
    UniqueFd() = default;
    explicit UniqueFd(int fd) noexcept : fd_(fd) {}
    UniqueFd(UniqueFd&& other) noexcept : fd_(other.release()) {}
    UniqueFd& operator=(UniqueFd&& other) noexcept;
    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;
    ~UniqueFd() { reset(); }

    [[nodiscard]] int get() const noexcept { return fd_; }
    [[nodiscard]] bool valid() const noexcept { return fd_ >= 0; }
    [[nodiscard]] int release() noexcept;
    void reset() noexcept;

private:
    int fd_ = -1;
};

// What a later start handed over.
class HandedOver {
public:
    HandedOver(std::string path, UniqueFd connection) : path_(std::move(path)), connection_(std::move(connection)) {}

    // The set file, absolute; empty: come to the front.
    [[nodiscard]] const std::string& path() const noexcept { return path_; }
    // Tells the later start it is taken. False: that start gave up waiting
    // (or is gone), so this isn't to be acted on. Once.
    [[nodiscard]] bool take();

private:
    std::string path_;
    UniqueFd connection_;
};

class InstanceSocket {
public:
    enum class Result {
        first,       // this is the running app of its group: listen() next
        handed_over, // the running app took it: quit
        no_answer,   // one runs but didn't answer in time: it was not taken
        unavailable, // no folder to meet in: this run is on its own
    };
    using Handler = std::function<void(std::shared_ptr<HandedOver>)>;

    static constexpr std::chrono::milliseconds default_timeout{5000};

    // `folders`: where to meet, the first usable one (default_folders()).
    explicit InstanceSocket(std::string_view group, std::vector<std::filesystem::path> folders = default_folders());
    ~InstanceSocket(); // stops listening; a later start is the first again
    InstanceSocket(const InstanceSocket&) = delete;
    InstanceSocket& operator=(const InstanceSocket&) = delete;

    // Becomes the group's running app, or hands `set_file` (absolute, or
    // empty) to the one there is. Starts that come before listen() wait for it.
    [[nodiscard]] Result start(const std::string& set_file, std::chrono::milliseconds timeout = default_timeout);

    // The first start: `handler` gets each hand-over, on the socket's thread.
    // It passes it to the message thread, which calls take().
    void listen(Handler handler);

    // See above; the last one is made if it isn't there.
    [[nodiscard]] static std::vector<std::filesystem::path> default_folders();

private:
    [[nodiscard]] bool lock();
    [[nodiscard]] bool open_socket();
    void serve() const;

    std::string lock_path_; // empty: no usable folder
    std::string socket_path_;
    UniqueFd lock_;
    UniqueFd socket_;
    UniqueFd stop_; // an eventfd: written once, the thread ends
    Handler handler_;
    std::thread thread_;
};

} // namespace pun::platform
