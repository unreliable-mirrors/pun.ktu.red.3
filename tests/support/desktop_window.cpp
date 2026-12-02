// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "support/desktop_window.hpp"

#include <juce_gui_basics/juce_gui_basics.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <dwmapi.h>
#endif

#if JUCE_MAC
#include <CoreGraphics/CoreGraphics.h>
#include <unistd.h>
#endif

#include "support/pump_messages.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#if defined(_WIN32)
#pragma comment(lib, "dwmapi.lib")
#endif

namespace pun::test {

namespace {

// Issue #268: a window larger than every display's work area can't be put
// where all its points are its own (past the screen's edge, or under the
// menu bar or the taskbar, the events go nowhere), so its test is skipped
// with the reason, on every platform. CI's screens are big enough for every
// test window (Windows and Linux 1920 x 1080); the macOS runner's 1024 x 768
// is not, and can't be changed without a third-party tool.
void skip_unless_it_fits(juce::Component& window)
{
    juce::Rectangle<int> largest;
    for (const auto& display : juce::Desktop::getInstance().getDisplays().displays) {
        const auto area = display.userBounds.toNearestInt();
        if (window.getWidth() <= area.getWidth() && window.getHeight() <= area.getHeight()) {
            return;
        }
        if (area.getWidth() * area.getHeight() > largest.getWidth() * largest.getHeight()) {
            largest = area;
        }
    }
    const std::string reason = "window " + std::to_string(window.getWidth()) + " x " +
                               std::to_string(window.getHeight()) + " doesn't fit the screen's work area " +
                               std::to_string(largest.getWidth()) + " x " + std::to_string(largest.getHeight());
    std::fprintf(stderr, "desktop window: %s; skipped\n", reason.c_str());
    SKIP(reason);
}

} // namespace

#if defined(_WIN32)

namespace {

// A window above ours that would take the mouse events on its rectangle:
// visible, not cloaked (a hidden store app's frame is visible but cloaked),
// not click-through (WS_EX_TRANSPARENT: overlays) and not empty. A layered
// window counts even where its pixels are clear: a covered point then moves
// the test window when it needn't, never the other way round.
bool takes_mouse_over(HWND other, const RECT& ours)
{
    if (IsWindowVisible(other) == 0 || IsIconic(other) != 0) {
        return false;
    }
    if ((GetWindowLongPtrW(other, GWL_EXSTYLE) & WS_EX_TRANSPARENT) != 0) {
        return false;
    }
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(other, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return false;
    }
    RECT r{};
    RECT overlap{};
    return GetWindowRect(other, &r) != 0 && IntersectRect(&overlap, &r, &ours) != 0;
}

struct TopmostSearch {
    HWND ours;
    RECT rect;
    DWORD process;
    bool found;
};

BOOL CALLBACK find_topmost_over(HWND other, LPARAM data)
{
    auto& s = *reinterpret_cast<TopmostSearch*>(data);
    DWORD process = 0;
    GetWindowThreadProcessId(other, &process);
    if (other != s.ours && process != s.process && (GetWindowLongPtrW(other, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0 &&
        takes_mouse_over(other, s.rect)) {
        s.found = true;
        return FALSE;
    }
    return TRUE;
}

// Another process's always-on-top window overlaps `window`: it may come back
// above it at any time (a click into it, or one that raises itself), so the
// window had better be somewhere else.
bool overlaps_others_topmost(juce::Component& window)
{
    auto* hwnd = static_cast<HWND>(window.getPeer()->getNativeHandle());
    TopmostSearch s{hwnd, {}, GetCurrentProcessId(), false};
    if (GetWindowRect(hwnd, &s.rect) == 0) {
        return false;
    }
    EnumWindows(find_topmost_over, reinterpret_cast<LPARAM>(&s));
    return s.found;
}

// The real cursor is over `window`: the OS then sends it the real mouse's
// moves (no button down) while a test pumps messages, which ends a press the
// test is holding through the peer.
bool under_cursor(juce::Component& window)
{
    auto* hwnd = static_cast<HWND>(window.getPeer()->getNativeHandle());
    POINT cursor{};
    RECT r{};
    return GetCursorPos(&cursor) != 0 && GetWindowRect(hwnd, &r) != 0 && PtInRect(&r, cursor) != 0;
}

// How far a place is from free: covered (its events would go nowhere) is
// worst, then another process's always-on-top window over it (may come back
// above it), then the cursor (harmless with the shield below). 0 is free.
int place_cost(juce::Component& window)
{
    return (desktop_window_uncovered(window) ? 0 : 4) + (overlaps_others_topmost(window) ? 2 : 0) +
           (under_cursor(window) ? 1 : 0);
}

// Issue #173: the user's real keyboard and mouse never reach a [desktop]
// test's windows. While a focus test holds the OS focus, the user's keys
// went to it whenever it pumped, and real mouse moves over it ended a press
// the test held. Thread hooks on the test's own message thread drop the real
// input before it is dispatched (this process only; nothing global). The
// tests' own events go through the peer (handleKeyPress, handleMouseEvent),
// not the message queue, so they are untouched.
LRESULT CALLBACK drop_real_input(int code, WPARAM w, LPARAM l)
{
    if (code >= 0) {
        return 1; // discarded
    }
    return CallNextHookEx(nullptr, code, w, l);
}

void shield_from_real_input()
{
    thread_local bool shielded = false;
    if (shielded) {
        return;
    }
    shielded = true;
    const DWORD thread = GetCurrentThreadId();
    // Kept until the thread ends (each test case is its own process).
    (void)SetWindowsHookExW(WH_KEYBOARD, drop_real_input, nullptr, thread);
    (void)SetWindowsHookExW(WH_MOUSE, drop_real_input, nullptr, thread);
}

} // namespace

bool desktop_window_uncovered(juce::Component& window)
{
    auto* peer = window.getPeer();
    if (peer == nullptr) {
        return false;
    }
    auto* hwnd = static_cast<HWND>(peer->getNativeHandle());
    RECT ours{};
    if (GetWindowRect(hwnd, &ours) == 0) {
        return false;
    }
    // Every top-level window above ours in the z-order.
    for (HWND above = GetWindow(hwnd, GW_HWNDPREV); above != nullptr; above = GetWindow(above, GW_HWNDPREV)) {
        if (takes_mouse_over(above, ours)) {
            return false;
        }
    }
    return true;
}

void show_on_desktop(juce::Component& window)
{
    skip_unless_it_fits(window);
    shield_from_real_input();
    window.setAlwaysOnTop(true);
    window.addToDesktop(0);
    window.setVisible(true);
    window.toFront(false);
    int best_cost = place_cost(window);
    if (best_cost == 0) {
        return;
    }
    const auto start = window.getPosition();
    auto best = start;
    // A 3 x 3 grid of each display's work area: the corners, the edges'
    // middles and the centre.
    std::vector<juce::Point<int>> places;
    for (const auto& display : juce::Desktop::getInstance().getDisplays().displays) {
        const auto area = display.userBounds.toNearestInt();
        const auto right = juce::jmax(area.getX(), area.getRight() - window.getWidth());
        const auto bottom = juce::jmax(area.getY(), area.getBottom() - window.getHeight());
        for (const int y : {area.getY(), (area.getY() + bottom) / 2, bottom}) {
            for (const int x : {area.getX(), (area.getX() + right) / 2, right}) {
                places.push_back({x, y});
            }
        }
    }
    for (const auto& place : places) {
        window.setTopLeftPosition(place);
        window.toFront(false);
        const int cost = place_cost(window);
        if (cost < best_cost) {
            best_cost = cost;
            best = place;
        }
        if (cost == 0) {
            break;
        }
    }
    // Issue #173: with no free place, the least bad one. The window stays on
    // top; a point covered when a test sends to it waits in send_mouse until
    // it is the window's again, and the cursor's moves are dropped.
    window.setTopLeftPosition(best);
    window.toFront(false);
    if (best != start) {
        std::fprintf(stderr, "desktop window: not free at (%d, %d), moved to (%d, %d)%s\n", start.x, start.y, best.x,
                     best.y, best_cost == 0 ? "" : " (the least covered place)");
    }
    if (best_cost >= 2) {
        std::fprintf(stderr, "desktop window: no free place (%s); sends wait while a point is covered\n",
                     best_cost >= 4 ? "another window is above it everywhere"
                                    : "another process's always-on-top window overlaps it everywhere");
    }
}

namespace {

// Waits, pumping messages, until `at` (inside the window) is the peer's again.
void wait_until_ours(juce::ComponentPeer& peer, juce::Point<float> at)
{
    const auto p = at.roundToInt();
    if (!peer.getComponent().getLocalBounds().contains(p) || peer.contains(p, true)) {
        return;
    }
    // What covers it, for the note (the window at the point, as contains() asks).
    auto* hwnd = static_cast<HWND>(peer.getNativeHandle());
    const double scale = peer.getPlatformScaleFactor();
    POINT screen{static_cast<LONG>(p.x * scale), static_cast<LONG>(p.y * scale)};
    (void)ClientToScreen(hwnd, &screen);
    const HWND cover = WindowFromPoint(screen);
    char cls[128] = {};
    DWORD process = 0;
    if (cover != nullptr) {
        (void)GetClassNameA(cover, cls, sizeof(cls));
        (void)GetWindowThreadProcessId(cover, &process);
    }

    const auto start = std::chrono::steady_clock::now();
    const bool ours = pump_messages_until(
        [&] { return !juce::ComponentPeer::isValidPeer(&peer) || peer.contains(p, true); }, std::chrono::seconds(10));
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    std::fprintf(stderr, "desktop window: (%d, %d) was covered by another window (%s, process %lu%s); %s after %lld ms\n",
                 p.x, p.y, cls, static_cast<unsigned long>(process), process == GetCurrentProcessId() ? ", ours" : "",
                 ours ? "free again" : "still covered, sent anyway", static_cast<long long>(ms.count()));
}

} // namespace

#else

// Elsewhere (X11: Xvfb, or WSLg; macOS: the CI runner's desktop) the window
// is shown in front, on a work area, and points are sent at once. On macOS
// it waits until the window server has its points as its own and, if
// another window covers part of it, moves to a free place (a note on stderr
// names the covering window).
bool desktop_window_uncovered(juce::Component& window)
{
    return window.getPeer() != nullptr;
}

#if JUCE_MAC
namespace {

// macOS (issue #268): a test executable is no app bundle, so AppKit starts
// it as a background process whose windows never reach the screen: the
// peer's contains() (the window server's window at a point) then says no,
// and JUCE drops the tests' mouse events. Made a regular app in front, once
// per process, as an app bundle is.
void make_foreground_app()
{
    static const bool done = [] {
        juce::Process::setDockIconVisible(true);
        juce::Process::makeForegroundProcess();
        return true;
    }();
    (void)done;
}

// Points spread over the window (5 x 3, 2 px in from the edges): the window
// is in place when the window server has each of them as the window's.
std::vector<juce::Point<int>> probes(const juce::Component& window)
{
    std::vector<juce::Point<int>> out;
    const auto r = window.getLocalBounds().reduced(2);
    for (int j = 0; j < 3; ++j) {
        for (int i = 0; i < 5; ++i) {
            out.push_back({r.getX() + r.getWidth() * i / 4, r.getY() + r.getHeight() * j / 2});
        }
    }
    return out;
}

// The first probe that isn't the window's, or none.
std::optional<juce::Point<int>> first_not_ours(juce::ComponentPeer& peer, const std::vector<juce::Point<int>>& points)
{
    for (const auto& p : points) {
        if (!peer.contains(p, true)) {
            return p;
        }
    }
    return std::nullopt;
}

// The on-screen windows at a point (desktop coordinates), front to back,
// for the note: whose, its layer and its bounds.
std::string windows_at(juce::Point<int> at)
{
    const CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    if (list == nullptr) {
        return "no window list";
    }
    std::string out;
    const CFIndex count = CFArrayGetCount(list);
    for (CFIndex i = 0; i < count; ++i) {
        const auto info = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(list, i));
        const auto bounds = static_cast<CFDictionaryRef>(CFDictionaryGetValue(info, kCGWindowBounds));
        CGRect r{};
        if (bounds == nullptr || !CGRectMakeWithDictionaryRepresentation(bounds, &r) ||
            !CGRectContainsPoint(r, CGPointMake(static_cast<CGFloat>(at.x), static_cast<CGFloat>(at.y)))) {
            continue;
        }
        int layer = 0;
        int pid = 0;
        if (const auto v = static_cast<CFNumberRef>(CFDictionaryGetValue(info, kCGWindowLayer))) {
            (void)CFNumberGetValue(v, kCFNumberIntType, &layer);
        }
        if (const auto v = static_cast<CFNumberRef>(CFDictionaryGetValue(info, kCGWindowOwnerPID))) {
            (void)CFNumberGetValue(v, kCFNumberIntType, &pid);
        }
        char owner[128] = "?";
        if (const auto v = static_cast<CFStringRef>(CFDictionaryGetValue(info, kCGWindowOwnerName))) {
            (void)CFStringGetCString(v, owner, sizeof(owner), kCFStringEncodingUTF8);
        }
        char line[256];
        std::snprintf(line, sizeof(line), "%s%s (pid %d%s, layer %d, %d,%d %d x %d)", out.empty() ? "" : "; ", owner,
                      pid, pid == static_cast<int>(getpid()) ? ", this test" : "", layer,
                      static_cast<int>(r.origin.x), static_cast<int>(r.origin.y), static_cast<int>(r.size.width),
                      static_cast<int>(r.size.height));
        out += line;
    }
    CFRelease(list);
    return out.empty() ? "none" : out;
}

} // namespace
#endif

void show_on_desktop(juce::Component& window)
{
    skip_unless_it_fits(window);
#if JUCE_MAC
    make_foreground_app();
#endif
    // On a work area it fits (macOS: not under the menu bar, whose points
    // aren't the window's). The tests send window-local points, so a move
    // doesn't change what they press.
    for (const auto& display : juce::Desktop::getInstance().getDisplays().displays) {
        const auto area = display.userBounds.toNearestInt();
        if (area.contains(window.getBounds())) {
            break;
        }
        if (window.getWidth() <= area.getWidth() && window.getHeight() <= area.getHeight()) {
            window.setBounds(window.getBounds().constrainedWithin(area));
            break;
        }
    }
    window.setAlwaysOnTop(true);
    window.addToDesktop(0);
    window.setVisible(true);
    window.toFront(false);
#if JUCE_MAC
    // The window server shows it a moment later: until then the window's
    // points aren't its own.
    auto* peer = window.getPeer();
    if (peer == nullptr) {
        return;
    }
    const auto points = probes(window);
    if (pump_messages_until([&] { return !first_not_ours(*peer, points).has_value(); }, std::chrono::seconds(5))) {
        return;
    }
    // Another window is over part of it (as on Windows, issue #155): the
    // first place on a work area where every probe is the window's.
    const auto start = window.getPosition();
    const auto covered = *first_not_ours(*peer, points);
    std::fprintf(stderr, "desktop window: (%d, %d) not the window's after 5 s; there: %s\n", covered.x, covered.y,
                 windows_at(peer->localToGlobal(covered)).c_str());
    for (const auto& display : juce::Desktop::getInstance().getDisplays().displays) {
        const auto area = display.userBounds.toNearestInt();
        const auto right = juce::jmax(area.getX(), area.getRight() - window.getWidth());
        const auto bottom = juce::jmax(area.getY(), area.getBottom() - window.getHeight());
        for (const int y : {area.getY(), (area.getY() + bottom) / 2, bottom}) {
            for (const int x : {area.getX(), (area.getX() + right) / 2, right}) {
                window.setTopLeftPosition(x, y);
                window.toFront(false);
                if (pump_messages_until([&] { return !first_not_ours(*peer, points).has_value(); },
                                        std::chrono::milliseconds(500))) {
                    std::fprintf(stderr, "desktop window: moved from (%d, %d) to (%d, %d)\n", start.x, start.y, x, y);
                    return;
                }
            }
        }
    }
    window.setTopLeftPosition(start);
    window.toFront(false);
    std::fprintf(stderr, "desktop window: no free place on the work area; left at (%d, %d)\n", start.x, start.y);
#endif
}

namespace {

void wait_until_ours(juce::ComponentPeer&, juce::Point<float>) {}

} // namespace

#endif

void send_mouse(juce::ComponentPeer& peer, juce::MouseInputSource::InputSourceType type, juce::Point<float> at,
                juce::ModifierKeys mods, float pressure, float orientation, juce::int64 time)
{
    wait_until_ours(peer, at);
    peer.handleMouseEvent(type, at, mods, pressure, orientation, time);
}

void send_wheel(juce::ComponentPeer& peer, juce::MouseInputSource::InputSourceType type, juce::Point<float> at,
                juce::int64 time, const juce::MouseWheelDetails& wheel)
{
    wait_until_ours(peer, at);
    peer.handleMouseWheel(type, at, time, wheel);
}

} // namespace pun::test
