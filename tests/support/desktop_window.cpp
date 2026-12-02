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

#include "support/pump_messages.hpp"

#include <chrono>
#include <cstdio>
#include <vector>

#if defined(_WIN32)
#pragma comment(lib, "dwmapi.lib")
#endif

namespace pun::test {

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

// Elsewhere (X11: Xvfb, or WSLg; macOS: the CI runner's empty desktop) the
// tests' display has no other windows to cover the test's or take its input,
// and the user's input doesn't reach it: the window is shown in front and
// points are sent at once.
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

} // namespace
#endif

void show_on_desktop(juce::Component& window)
{
#if JUCE_MAC
    make_foreground_app();
#endif
    window.setAlwaysOnTop(true);
    window.addToDesktop(0);
    window.setVisible(true);
    window.toFront(false);
#if JUCE_MAC
    // The window server shows it a moment later: until then the window's
    // points aren't its own.
    auto* peer = window.getPeer();
    const auto centre = window.getLocalBounds().getCentre();
    if (peer != nullptr &&
        !pump_messages_until([&] { return peer->contains(centre, true); }, std::chrono::seconds(5))) {
        const auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userBounds.toNearestInt();
        std::fprintf(stderr, "desktop window: (%d, %d) not the window's after 5 s; screen work area %d x %d at (%d, %d)\n",
                     centre.x, centre.y, area.getWidth(), area.getHeight(), area.getX(), area.getY());
    }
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
