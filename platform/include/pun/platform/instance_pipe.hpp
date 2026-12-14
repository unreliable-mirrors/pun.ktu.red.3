// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// One running app on Windows (issue #365, ADR 0371): the first start holds a
// named mutex and listens on a named pipe; a later start hands its set file to
// it and waits for the answer. The Windows side of instance_socket.hpp, with
// the same parts. (JUCE's message between two apps has no answer and goes to every
// JUCE program's window in turn, 8 s each at most: a set was lost, unsaid, when
// the running app took longer to start, or when several starts came together
// and waited for each other.)
//
// - The mutex is JUCE's InterProcessLock's, by the name "<group>-instance", so
//   versions up to 3.0.2 and this one don't both run. It goes with the
//   process, however that ends.
// - The pipe: \\.\pipe\<group>-<this user's SID>. Only this user can open it,
//   not over the network, and a later start checks that it is this user's.
// - A message is one absolute path (UTF-8), or nothing ("come to the front"),
//   and a 0 at the end. The running app answers one byte when its message
//   thread takes it; until then the later start waits, at most its time-out.
//   One that gave up is gone, and its message is dropped, so a set never opens
//   after the player was told it couldn't.
//
// No JUCE here, and nothing of it on the audio thread: the pipe has its own
// thread, which only reads and passes on.

#if !defined(_WIN32)
#error "instance_pipe.hpp is for Windows"
#endif

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace pun::platform {

// A Windows HANDLE, closed with its owner (null: none).
class UniqueHandle {
public:
    UniqueHandle() = default;
    explicit UniqueHandle(void* handle) noexcept; // INVALID_HANDLE_VALUE counts as none
    UniqueHandle(UniqueHandle&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
    UniqueHandle& operator=(UniqueHandle&& other) noexcept;
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    ~UniqueHandle() { reset(); }

    [[nodiscard]] void* get() const noexcept { return handle_; }
    [[nodiscard]] bool valid() const noexcept { return handle_ != nullptr; }
    void reset() noexcept;

private:
    void* handle_ = nullptr;
};

// What a later start handed over.
class HandedOver {
public:
    HandedOver(std::string path, UniqueHandle connection) : path_(std::move(path)), connection_(std::move(connection)) {}

    // The set file, absolute, UTF-8; empty: come to the front.
    [[nodiscard]] const std::string& path() const noexcept { return path_; }
    // Tells the later start it is taken. False: that start gave up waiting
    // (or is gone), so this isn't to be acted on. Once.
    [[nodiscard]] bool take();

private:
    std::string path_;
    UniqueHandle connection_;
};

class InstancePipe {
public:
    enum class Result {
        first,       // this is the running app of its group: listen() next
        handed_over, // the running app took it: quit
        no_answer,   // one runs but didn't answer in time: it was not taken
        unavailable, // no mutex or no pipe to be had: this run is on its own
    };
    using Handler = std::function<void(std::shared_ptr<HandedOver>)>;

    // Longer than JUCE's 8 s: the running app may be in a slow start, which
    // can't answer before its window is open.
    static constexpr std::chrono::milliseconds default_timeout{10000};

    explicit InstancePipe(std::string_view group);
    ~InstancePipe(); // stops listening; a later start is the first again
    InstancePipe(const InstancePipe&) = delete;
    InstancePipe& operator=(const InstancePipe&) = delete;

    // Becomes the group's running app, or hands `set_file` (absolute, UTF-8,
    // or empty) to the one there is, which may then come to the front. Starts
    // that come before listen() wait for it.
    [[nodiscard]] Result start(const std::string& set_file, std::chrono::milliseconds timeout = default_timeout);

    // The first start: `handler` gets each hand-over, on the pipe's thread.
    // It passes it to the message thread, which calls take().
    void listen(Handler handler);

private:
    enum class Lock { ours, another, failed };
    [[nodiscard]] Lock lock();
    [[nodiscard]] UniqueHandle new_pipe(bool first) const;
    void serve(UniqueHandle pipe) const;

    std::string sid_; // this user's; empty: not known
    std::wstring mutex_name_;
    std::wstring pipe_name_;
    UniqueHandle mutex_;
    UniqueHandle pipe_; // made by start(), listened on by the thread
    UniqueHandle stop_; // an event: set once, the thread ends
    Handler handler_;
    std::thread thread_;
};

} // namespace pun::platform
