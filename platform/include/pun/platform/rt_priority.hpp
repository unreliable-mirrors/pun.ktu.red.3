// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#pragma once

// The audio thread's real-time priority on Linux (issue #267, ADR 0311,
// 0315).
//
// - JUCE 8's ALSA thread starts at Thread::Priority::high, which on Linux is
//   SCHED_OTHER: it never asks for real-time scheduling. A JACK client's
//   thread is the JACK server's, real-time when the server runs so.
// - So the device adapter checks on the first callback after each start (on
//   the audio thread): it reads the thread's scheduling, and when it is not
//   real-time asks for SCHED_FIFO once (at realtime_request_priority, within
//   RLIMIT_RTPRIO) and reads it again. All of it is system calls: no
//   allocation, no lock, no waiting (ADR 0003).
// - The result goes to the message thread through one atomic word; the app
//   says what it means (rt_notice): on Linux only, once, in the utility
//   window's device info, the log and the top bar, naming the usual fix.
// - Windows and macOS: nothing is read or asked, nothing is said.
// - Android (issue #279): Oboe's callback thread is AAudio's, which Android
//   makes SCHED_FIFO for a low-latency stream; an app can't raise it
//   (no CAP_SYS_NICE) and the player has no limits to change. So the thread
//   is read, never asked for, and only the log and the utility window say
//   what it got: an Android line, no Linux fix, no top-bar message.
//
// Everything that touches the OS is injectable (RtPriorityProbe), so the
// path is tested on any host without an audio device.

#include <juce_core/juce_core.h>

#include <cstdint>
#include <functional>
#include <optional>

namespace pun::platform {

enum class Os : std::uint8_t { windows, macos, gnu_linux, android };

[[nodiscard]] constexpr Os this_os() noexcept
{
#if defined(_WIN32)
    return Os::windows;
#elif defined(__APPLE__)
    return Os::macos;
#elif defined(__ANDROID__)
    return Os::android;
#else
    return Os::gnu_linux;
#endif
}

// Linux's scheduling policies (the kernel's values, so tests on any host can
// build schedules).
namespace sched {
inline constexpr int other = 0;
inline constexpr int fifo = 1;
inline constexpr int rr = 2;
inline constexpr int batch = 3;
inline constexpr int idle = 5;
inline constexpr int deadline = 6;
} // namespace sched

// "SCHED_OTHER", "SCHED_FIFO", ...; "SCHED_?" for anything else.
[[nodiscard]] const char* sched_policy_name(int policy) noexcept;

// A thread's scheduling as the kernel has it.
struct ThreadSchedule {
    bool known = false; // false: not read (not Linux) or the read failed
    int policy = sched::other;
    int priority = 0;   // 1-99 for FIFO and RR, 0 otherwise
    [[nodiscard]] bool realtime() const noexcept
    {
        return known && (policy == sched::fifo || policy == sched::rr || policy == sched::deadline);
    }
    bool operator==(const ThreadSchedule&) const = default;
};

// The calling thread's scheduling. Linux and Android: sched_getscheduler and
// sched_getparam (system calls; no allocation, no lock), safe on the audio
// thread. Elsewhere: {} at once.
[[nodiscard]] ThreadSchedule read_thread_schedule() noexcept;

// Linux: asks for SCHED_FIFO at `priority` for the calling thread
// (sched_setscheduler, one system call); false when refused. Elsewhere:
// false at once.
bool request_realtime(int priority) noexcept;

// Linux: RLIMIT_RTPRIO's soft limit (unlimited counts as 99). Elsewhere, or
// when it can't be read: nullopt. Message thread.
[[nodiscard]] std::optional<int> rtprio_limit();

// The SCHED_FIFO priority the adapter asks for: JUCE's default real-time
// priority (50 of 1-99), at most the limit. A limit of 0 (or none known)
// still asks for 50: root or CAP_SYS_NICE may grant it.
inline constexpr int default_realtime_priority = 50;
[[nodiscard]] int realtime_request_priority(std::optional<int> limit) noexcept;

// The OS side, replaceable for tests. `read` and `request` run on the audio
// thread (they must not allocate or lock), `limit` on the message thread.
struct RtPriorityProbe {
    Os os = this_os();
    std::function<ThreadSchedule()> read = read_thread_schedule;
    std::function<bool(int priority)> request = request_realtime;
    std::function<std::optional<int>()> limit = rtprio_limit;
};

// What the first callback after a start found.
struct RtCheck {
    ThreadSchedule schedule; // after asking, when it asked
    bool asked = false;      // it wasn't real-time: SCHED_FIFO was asked for
    bool granted = false;    // ... and the kernel said yes
    int asked_priority = 0;
    bool operator==(const RtCheck&) const = default;
};

// The check and the start it belongs to (AudioDeviceAdapter::prepares()'s
// low 32 bits; 0: none yet) in one word, for one atomic store on the audio
// thread and one load on the message thread.
[[nodiscard]] std::uint64_t pack_rt_check(std::uint32_t start, const RtCheck& check) noexcept;
[[nodiscard]] std::uint32_t rt_check_start(std::uint64_t packed) noexcept;
[[nodiscard]] RtCheck unpack_rt_check(std::uint64_t packed) noexcept;

// What the app says about a check (empty strings: nothing to say).
struct RtNotice {
    bool known = false;  // Linux or Android, and the thread was read
    bool problem = false; // ... and it is not real-time
    juce::String summary; // the device info's "Real-time:" value: "yes (SCHED_FIFO 50)", "NO (SCHED_OTHER)"
    juce::String fix;     // problem: what it means and the usual fix, one paragraph
    juce::String log;     // one log line, either way
    juce::String bar;     // problem on Linux: the top bar's message (none on Android)
    bool operator==(const RtNotice&) const = default;
};

// `device_type`: the open device's driver type (JACK gets its own fix).
[[nodiscard]] RtNotice rt_notice(Os os, const RtCheck& check, std::optional<int> limit,
                                 const juce::String& device_type);

// Debug (--demo-rt-warning, issue #388): the notice for an ALSA thread left at
// SCHED_OTHER, SCHED_FIFO 50 asked for and refused, RLIMIT_RTPRIO 0: what
// Linux says, on any platform, for the manual's picture.
[[nodiscard]] RtNotice demo_rt_notice();

// Says it once (message thread): the log line when it is new, the bar's
// message the first time there is a problem in the session.
class RtNoticeWatch {
public:
    // The line to log now, or empty (nothing known, or the line logged last).
    [[nodiscard]] juce::String log_line(const RtNotice& notice);
    // The bar message to post now, or empty.
    [[nodiscard]] juce::String bar_message(const RtNotice& notice);

private:
    juce::String last_logged_;
    bool bar_posted_ = false;
};

} // namespace pun::platform
