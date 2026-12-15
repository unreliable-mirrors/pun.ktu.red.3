// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/rt_priority.hpp>

#include <algorithm>

#if defined(__linux__)
#include <sched.h>
#include <sys/resource.h>
#endif

namespace pun::platform {

const char* sched_policy_name(int policy) noexcept
{
    switch (policy) {
    case sched::other:
        return "SCHED_OTHER";
    case sched::fifo:
        return "SCHED_FIFO";
    case sched::rr:
        return "SCHED_RR";
    case sched::batch:
        return "SCHED_BATCH";
    case sched::idle:
        return "SCHED_IDLE";
    case sched::deadline:
        return "SCHED_DEADLINE";
    default:
        return "SCHED_?";
    }
}

#if defined(__linux__)
static_assert(SCHED_OTHER == sched::other && SCHED_FIFO == sched::fifo && SCHED_RR == sched::rr
              && SCHED_BATCH == sched::batch && SCHED_IDLE == sched::idle);
#endif

ThreadSchedule read_thread_schedule() noexcept
{
#if defined(__linux__)
    // pid 0: the calling thread (Linux schedules threads). Not
    // pthread_getschedparam: glibc takes the thread's lock there and may
    // answer from what it cached when JUCE created the thread.
    const int policy = sched_getscheduler(0);
    sched_param param{};
    if (policy < 0 || sched_getparam(0, &param) != 0) {
        return {};
    }
    // SCHED_RESET_ON_FORK may be or-ed into the policy.
    return {true, policy & ~SCHED_RESET_ON_FORK, param.sched_priority};
#else
    return {};
#endif
}

bool request_realtime([[maybe_unused]] int priority) noexcept
{
#if defined(__linux__)
    sched_param param{};
    param.sched_priority = priority;
    return sched_setscheduler(0, SCHED_FIFO, &param) == 0;
#else
    return false;
#endif
}

std::optional<int> rtprio_limit()
{
#if defined(__linux__)
    rlimit limit{};
    if (getrlimit(RLIMIT_RTPRIO, &limit) != 0) {
        return std::nullopt;
    }
    if (limit.rlim_cur == RLIM_INFINITY || limit.rlim_cur > 99) {
        return 99;
    }
    return static_cast<int>(limit.rlim_cur);
#else
    return std::nullopt;
#endif
}

int realtime_request_priority(std::optional<int> limit) noexcept
{
    if (!limit.has_value() || *limit <= 0) {
        return default_realtime_priority;
    }
    return std::min(*limit, default_realtime_priority);
}

// Bits 0-31: the start; 32: known; 33: asked; 34: granted; 40-47: the
// policy; 48-55: the priority; 56-63: the priority asked for.
std::uint64_t pack_rt_check(std::uint32_t start, const RtCheck& c) noexcept
{
    const auto byte = [](int v) { return static_cast<std::uint64_t>(static_cast<std::uint8_t>(std::clamp(v, 0, 255))); };
    return std::uint64_t{start} | (std::uint64_t{c.schedule.known} << 32) | (std::uint64_t{c.asked} << 33)
         | (std::uint64_t{c.granted} << 34) | (byte(c.schedule.policy) << 40) | (byte(c.schedule.priority) << 48)
         | (byte(c.asked_priority) << 56);
}

std::uint32_t rt_check_start(std::uint64_t packed) noexcept
{
    return static_cast<std::uint32_t>(packed & 0xffff'ffffu);
}

RtCheck unpack_rt_check(std::uint64_t packed) noexcept
{
    const auto byte = [packed](int shift) { return static_cast<int>((packed >> shift) & 0xffu); };
    RtCheck c;
    c.schedule.known = ((packed >> 32) & 1u) != 0;
    c.asked = ((packed >> 33) & 1u) != 0;
    c.granted = ((packed >> 34) & 1u) != 0;
    c.schedule.policy = byte(40);
    c.schedule.priority = byte(48);
    c.asked_priority = byte(56);
    return c;
}

namespace {

juce::String limit_text(std::optional<int> limit)
{
    return "RLIMIT_RTPRIO " + (limit.has_value() ? juce::String(*limit) : juce::String("unknown"));
}

juce::String schedule_text(const ThreadSchedule& s)
{
    juce::String text = sched_policy_name(s.policy);
    if (s.realtime()) {
        text << " " << s.priority;
    }
    return text;
}

const char* const limits_fix = "sudo usermod -aG audio $USER, and /etc/security/limits.d/audio.conf with the lines "
                               "\"@audio - rtprio 95\" and \"@audio - memlock unlimited\"; then log out and in again.";

} // namespace

RtNotice rt_notice(Os os, const RtCheck& check, std::optional<int> limit, const juce::String& device_type)
{
    RtNotice n;
    if ((os != Os::gnu_linux && os != Os::android) || !check.schedule.known) {
        return n;
    }
    n.known = true;
    const auto& s = check.schedule;
    if (os == Os::android) {
        // Issue #279: AAudio's thread, whatever Android gave it; nothing was
        // asked, and there is no fix to name, so no bar message.
        if (s.realtime()) {
            n.summary = "yes (" + schedule_text(s) + ")";
            n.log = "audio thread: real-time priority, " + schedule_text(s) + " (Android's, for the stream)";
            return n;
        }
        n.problem = true;
        n.summary = "NO (" + schedule_text(s) + ")";
        n.fix = "The audio thread runs without real-time priority (Android gives it to low-latency audio streams, and "
                "this stream didn't get it), so other apps can delay it: clicks under load. A larger buffer leaves "
                "more room.";
        n.log = "audio thread: NO real-time priority, " + schedule_text(s) + ". " + n.fix;
        return n;
    }
    if (s.realtime()) {
        n.summary = "yes (" + schedule_text(s) + ")";
        n.log = "audio thread: real-time priority, " + schedule_text(s) + " ("
              + (check.asked ? juce::String("asked for; ") : juce::String()) + limit_text(limit) + ")";
        return n;
    }
    n.problem = true;
    n.summary = "NO (" + schedule_text(s) + ")";
    const bool jack = device_type == "JACK";
    n.fix << (jack ? "The JACK server's audio thread" : "The audio thread")
          << " runs without real-time priority, so other programs can delay it: clicks under load. Fix: ";
    if (jack) {
        n.fix << "run the JACK server real-time (jackd -R, or PipeWire's JACK, which gets it through rtkit) with the "
                 "audio group's real-time limits: "
              << limits_fix;
    } else {
        n.fix << "give the audio group real-time limits and join it: " << limits_fix
              << " Or play through JACK (PipeWire's JACK gets real-time priority through rtkit).";
    }
    n.log << "audio thread: NO real-time priority, " << schedule_text(s) << " (";
    if (check.asked) {
        n.log << "asked for SCHED_FIFO " << check.asked_priority << ": " << (check.granted ? "granted" : "refused")
              << "; ";
    }
    n.log << limit_text(limit) << "). " << n.fix;
    n.bar = "NO REAL-TIME PRIORITY: SEE UTILITY WINDOW";
    return n;
}

RtNotice demo_rt_notice()
{
    RtCheck check;
    check.schedule = {true, sched::other, 0};
    check.asked = true;
    check.granted = false;
    check.asked_priority = default_realtime_priority;
    return rt_notice(Os::gnu_linux, check, 0, "ALSA");
}

juce::String RtNoticeWatch::log_line(const RtNotice& notice)
{
    if (!notice.known || notice.log == last_logged_) {
        return {};
    }
    last_logged_ = notice.log;
    return notice.log;
}

juce::String RtNoticeWatch::bar_message(const RtNotice& notice)
{
    if (!notice.problem || notice.bar.isEmpty() || bar_posted_) {
        return {};
    }
    bar_posted_ = true;
    return notice.bar;
}

} // namespace pun::platform
