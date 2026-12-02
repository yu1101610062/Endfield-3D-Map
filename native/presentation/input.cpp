#include "ui.hpp"
#include <windowsx.h>
#include <mutex>

namespace endfield_map::presentation {
namespace {
SRWLOCK policy_lock = SRWLOCK_INIT;
struct Policy {
    bool visible = false, locked = true;
    Rect bounds, button;
} policy;
std::atomic<int> wheel{0};
HWND window = nullptr;
WNDPROC previous = nullptr;
bool held[2]{};
LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    bool eat = false;
    if (message == WM_KILLFOCUS) {
        held[0] = held[1] = false;
        wheel = 0;
    }
    if (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP || message == WM_RBUTTONDOWN ||
        message == WM_RBUTTONUP || message == WM_MOUSEWHEEL) {
        Policy p;
        if (TryAcquireSRWLockShared(&policy_lock)) {
            p = policy;
            ReleaseSRWLockShared(&policy_lock);
        }
        POINT point;
        GetCursorPos(&point);
        ScreenToClient(hwnd, &point);
        bool over = p.visible && cursor_available(hwnd) &&
                    (p.locked ? p.button.contains(float(point.x), float(point.y))
                              : p.bounds.contains(float(point.x), float(point.y)));
        if (message == WM_MOUSEWHEEL) {
            if (over && !p.locked) {
                wheel.fetch_add(GET_WHEEL_DELTA_WPARAM(wp));
                eat = true;
            }
        } else {
            unsigned b = message == WM_RBUTTONDOWN || message == WM_RBUTTONUP ? 1 : 0;
            bool down = message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN;
            if (down) {
                held[b] = over;
                eat = over;
            } else {
                eat = held[b];
                held[b] = false;
            }
        }
    }
    // Movement, WM_INPUT, keyboard and focus always reach the game's input-mode
    // detector, including when a controller hides a cursor above our panels.
    if (eat)
        return 0;
    return CallWindowProcW(previous, hwnd, message, wp, lp);
}
} // namespace
bool cursor_available(HWND hwnd) {
    CURSORINFO c{sizeof(c)};
    return GetForegroundWindow() == hwnd && GetCursorInfo(&c) && (c.flags & CURSOR_SHOWING);
}
void install_input(HWND hwnd) {
    if (window == hwnd)
        return;
    if (window && IsWindow(window) &&
        reinterpret_cast<WNDPROC>(GetWindowLongPtrW(window, GWLP_WNDPROC)) == proc)
        SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(previous));
    window = hwnd;
    previous =
        reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(proc)));
}
void set_input_regions(bool visible, bool locked, Rect bounds, Rect button) {
    AcquireSRWLockExclusive(&policy_lock);
    policy = {visible, locked, bounds, button};
    ReleaseSRWLockExclusive(&policy_lock);
}
float take_wheel() {
    return wheel.exchange(0) / 120.f;
}
} // namespace endfield_map::presentation
