// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/engine/audio_thread_guard.hpp>

#if PUN_RT_GUARD_ENABLED

#include <cstdio>
#include <cstdlib>

namespace pun::engine {

namespace {

// Per-thread state only (ADR 0007: no state shared between engine instances).
// Both are constant-initialised PODs, so reading them from operator new is
// safe at any point in a thread's life, including before main().
constinit thread_local const AudioThreadGuard* tl_active_guard = nullptr;
constinit thread_local bool tl_reporting = false;

} // namespace

void AudioThreadGuard::report(Violation violation) const noexcept
{
    if (handler_ != nullptr) {
        handler_(context_, violation);
        return;
    }
    std::fputs("pun::engine: ", stderr);
    std::fputs(to_string(violation), stderr);
    std::fputs(" (ADR 0003)\n", stderr);
    std::abort();
}

AudioThreadScope::AudioThreadScope(const AudioThreadGuard& guard) noexcept
    : previous_(tl_active_guard)
{
    tl_active_guard = &guard;
}

AudioThreadScope::~AudioThreadScope()
{
    tl_active_guard = previous_;
}

bool is_audio_thread() noexcept
{
    return tl_active_guard != nullptr;
}

namespace detail {

void check_audio_thread(Violation violation) noexcept
{
    const AudioThreadGuard* guard = tl_active_guard;
    if (guard == nullptr || tl_reporting) {
        return;
    }
    // Suspend the guard on this thread while the handler runs, so a handler
    // that allocates (or the stderr path) does not recurse.
    tl_reporting = true;
    guard->report(violation);
    tl_reporting = false;
}

} // namespace detail

} // namespace pun::engine

#else

// Release: nothing to compile. Keep the TU non-empty for strict modes.
namespace pun::engine::detail {
[[maybe_unused]] constexpr bool audio_thread_guard_compiled_out = true;
} // namespace pun::engine::detail

#endif
