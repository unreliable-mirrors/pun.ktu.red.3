#include "support/desktop_window.hpp"

#include <juce_gui_basics/juce_gui_basics.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <dwmapi.h>

#include "support/pump_messages.hpp"

#include <chrono>
#include <cstdio>
#include <optional>
#include <vector>

#pragma comment(lib, "dwmapi.lib")

namespace pun::test {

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

bool free_here(juce::Component& window)
{
    return desktop_window_uncovered(window) && !overlaps_others_topmost(window) && !under_cursor(window);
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
    window.setAlwaysOnTop(true);
    window.addToDesktop(0);
    window.setVisible(true);
    window.toFront(false);
    if (free_here(window)) {
        return;
    }
    const auto start = window.getPosition();
    std::vector<juce::Point<int>> places;
    for (const auto& display : juce::Desktop::getInstance().getDisplays().displays) {
        const auto area = display.userBounds.toNearestInt();
        const auto right = juce::jmax(area.getX(), area.getRight() - window.getWidth());
        const auto bottom = juce::jmax(area.getY(), area.getBottom() - window.getHeight());
        places.push_back({area.getX(), area.getY()});
        places.push_back({right, area.getY()});
        places.push_back({area.getX(), bottom});
        places.push_back({right, bottom});
        places.push_back({(area.getX() + right) / 2, (area.getY() + bottom) / 2});
    }
    for (const auto& place : places) {
        window.setTopLeftPosition(place);
        window.toFront(false);
        if (free_here(window)) {
            std::fprintf(stderr, "desktop window: not free at (%d, %d), moved to (%d, %d)\n", start.x, start.y,
                         place.x, place.y);
            return;
        }
    }
    window.setTopLeftPosition(start);
    window.toFront(false);
    std::fprintf(stderr, "desktop window: no free place (another always-on-top window or the cursor is over it "
                         "everywhere); its clicks may be lost\n");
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

bool take_keyboard_focus(juce::Component& c)
{
    auto* peer = c.getPeer();
    if (peer == nullptr) {
        return false;
    }
    using clock = std::chrono::steady_clock;
    std::optional<clock::time_point> since;
    return pump_messages_until(
        [&] {
            if (!juce::ComponentPeer::isValidPeer(peer)) {
                return false;
            }
            if (peer->isFocused() && c.hasKeyboardFocus(false)) {
                if (!since) {
                    since = clock::now();
                }
                return clock::now() - *since >= std::chrono::milliseconds(50);
            }
            since.reset();
            c.grabKeyboardFocus();
            return false;
        },
        std::chrono::seconds(3));
}

} // namespace pun::test
