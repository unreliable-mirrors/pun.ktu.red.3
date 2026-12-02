// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

// Debug-build allocation trap (ADR 0003, issue #2).
//
// Replaces every global operator new / operator delete overload so that a
// call on a thread marked by pun::engine::AudioThreadScope is reported to that
// scope's AudioThreadGuard. Built as its own object library
// (pun::engine_alloc_hook) and linked into executables, not into the engine
// library: the global allocation functions are process-wide by language rule
// (one definition per program), so whether to replace them is the
// executable's decision. A plugin or host build can leave it out.
//
// The replacement holds no state of its own. It only reads the calling
// thread's thread_local mark, so several engine instances in one process
// still report to their own handlers (ADR 0007).
//
// In release builds (PUN_RT_GUARD_ENABLED == 0) this file defines nothing and
// the standard library's allocation functions are used unchanged.

#include <pun/engine/audio_thread_guard.hpp>

#if PUN_RT_GUARD_ENABLED

#include <cstddef>
#include <cstdlib>
#include <new>

#ifdef _MSC_VER
#include <malloc.h>
#endif

namespace {

using pun::engine::Violation;
using pun::engine::detail::check_audio_thread;

void* allocate(std::size_t size)
{
    check_audio_thread(Violation::allocation);
    if (size == 0) {
        size = 1;
    }
    for (;;) {
        if (void* p = std::malloc(size)) {
            return p;
        }
        std::new_handler handler = std::get_new_handler();
        if (handler == nullptr) {
            throw std::bad_alloc();
        }
        handler();
    }
}

void* allocate_aligned(std::size_t size, std::align_val_t alignment)
{
    check_audio_thread(Violation::allocation);
    const auto align = static_cast<std::size_t>(alignment);
    if (size == 0) {
        size = 1;
    }
    for (;;) {
#ifdef _MSC_VER
        void* p = _aligned_malloc(size, align);
#else
        // posix_memalign (glibc and macOS alike, issue #268): no rule that the
        // size be a multiple of the alignment, nor a deployment target for
        // aligned_alloc (macOS 10.15); the alignment at least a pointer's.
        void* p = nullptr;
        if (posix_memalign(&p, align < sizeof(void*) ? sizeof(void*) : align, size) != 0) {
            p = nullptr;
        }
#endif
        if (p != nullptr) {
            return p;
        }
        std::new_handler handler = std::get_new_handler();
        if (handler == nullptr) {
            throw std::bad_alloc();
        }
        handler();
    }
}

void deallocate(void* p) noexcept
{
    if (p != nullptr) {
        check_audio_thread(Violation::deallocation);
        std::free(p);
    }
}

void deallocate_aligned(void* p) noexcept
{
    if (p != nullptr) {
        check_audio_thread(Violation::deallocation);
#ifdef _MSC_VER
        _aligned_free(p);
#else
        std::free(p);
#endif
    }
}

} // namespace

// clang-format off
void* operator new(std::size_t size) { return allocate(size); }
void* operator new[](std::size_t size) { return allocate(size); }
void* operator new(std::size_t size, std::align_val_t al) { return allocate_aligned(size, al); }
void* operator new[](std::size_t size, std::align_val_t al) { return allocate_aligned(size, al); }

void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    try { return allocate(size); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    try { return allocate(size); } catch (...) { return nullptr; }
}
void* operator new(std::size_t size, std::align_val_t al, const std::nothrow_t&) noexcept
{
    try { return allocate_aligned(size, al); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t size, std::align_val_t al, const std::nothrow_t&) noexcept
{
    try { return allocate_aligned(size, al); } catch (...) { return nullptr; }
}

void operator delete(void* p) noexcept { deallocate(p); }
void operator delete[](void* p) noexcept { deallocate(p); }
void operator delete(void* p, std::size_t) noexcept { deallocate(p); }
void operator delete[](void* p, std::size_t) noexcept { deallocate(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { deallocate(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { deallocate(p); }

void operator delete(void* p, std::align_val_t) noexcept { deallocate_aligned(p); }
void operator delete[](void* p, std::align_val_t) noexcept { deallocate_aligned(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { deallocate_aligned(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { deallocate_aligned(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { deallocate_aligned(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { deallocate_aligned(p); }
// clang-format on

#else

namespace pun::engine::detail {
[[maybe_unused]] constexpr bool alloc_hook_compiled_out = true;
} // namespace pun::engine::detail

#endif
