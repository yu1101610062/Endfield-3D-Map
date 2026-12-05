#include "desktop.hpp"
#include "display_protocol.hpp"
#include "software.hpp"
#include <windowsx.h>
#include <thread>

namespace endfield_map::presentation {
namespace {
struct WindowInput {
    float wheel = 0;
    bool close = false;
};
LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    auto *input = reinterpret_cast<WindowInput *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto *create = reinterpret_cast<CREATESTRUCTW *>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    if (message == WM_MOUSEACTIVATE)
        return MA_NOACTIVATE;
    if (input && ImGui::GetCurrentContext()) {
        auto &io = ImGui::GetIO();
        switch (message) {
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_RBUTTONUP: {
            auto mouse = POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ClientToScreen(hwnd, &mouse);
            io.AddMousePosEvent(float(mouse.x - GetSystemMetrics(SM_XVIRTUALSCREEN)),
                                float(mouse.y - GetSystemMetrics(SM_YVIRTUALSCREEN)));
            bool down = message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN;
            if (down)
                SetCapture(hwnd);
            io.AddMouseButtonEvent(message == WM_LBUTTONDOWN || message == WM_LBUTTONUP ? 0 : 1, down);
            if (!down && !(wp & (MK_LBUTTON | MK_RBUTTON)) && GetCapture() == hwnd)
                ReleaseCapture();
            return 0;
        }
        case WM_CAPTURECHANGED:
        case WM_CANCELMODE:
            io.AddMouseButtonEvent(0, false);
            io.AddMouseButtonEvent(1, false);
            return 0;
        case WM_MOUSEWHEEL:
            input->wheel += GET_WHEEL_DELTA_WPARAM(wp) / float(WHEEL_DELTA);
            return 0;
        case WM_CLOSE:
            input->close = true;
            return 0;
        }
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

struct Window {
    HWND hwnd = nullptr;
    explicit Window(WindowInput &input, HWND owner = nullptr) {
        constexpr DWORD style = WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
        hwnd = CreateWindowExW(style, L"EndfieldMap.CpuWindow", L"终末地三视图", WS_POPUP, 0, 0, 1, 1, owner,
                               nullptr, GetModuleHandleW(nullptr), &input);
        win32::check(hwnd != nullptr, "Create desktop map");
    }
    ~Window() {
        DestroyWindow(hwnd);
    }
    Window(const Window &) = delete;
    Window &operator=(const Window &) = delete;
};
struct Desktop {
    WindowInput input;
    Window map{input}, unlock{input, map.hwnd};
    Software software;
    bool transparent = false, shown = false;
    RECT last_button{};
    POINT last_origin{};
    Desktop() {
        // Cross-process hit testing cannot rely on HTTRANSPARENT. The locked
        // DIB passes clicks through, with a separate hit target over its button.
        win32::check(SetLayeredWindowAttributes(unlock.hwnd, 0, 1, LWA_ALPHA) != FALSE,
                     "Create unlock target");
    }
    void present(const Frame &frame, POINT origin, bool cursor) {
        if (!frame.visible) {
            if (shown) {
                ShowWindow(unlock.hwnd, SW_HIDE);
                ShowWindow(map.hwnd, SW_HIDE);
                if (GetCapture())
                    ReleaseCapture();
                ImGui::GetIO().AddMouseButtonEvent(0, false);
                ImGui::GetIO().AddMouseButtonEvent(1, false);
                shown = false;
            }
            return;
        }
        bool pass = frame.locked || !cursor;
        if (pass != transparent) {
            auto style = GetWindowLongPtrW(map.hwnd, GWL_EXSTYLE);
            SetWindowLongPtrW(map.hwnd, GWL_EXSTYLE,
                              pass ? style | WS_EX_TRANSPARENT : style & ~WS_EX_TRANSPARENT);
            transparent = pass;
        }
        if (software.render(frame) || !shown || origin.x != last_origin.x || origin.y != last_origin.y) {
            last_origin = origin;
            auto &surface = software.surface();
            POINT dest{origin.x + LONG(frame.rect.x), origin.y + LONG(frame.rect.y)}, from{};
            SIZE size{surface.width(), surface.height()};
            BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            win32::check(UpdateLayeredWindow(map.hwnd, nullptr, &dest, &size, surface.dc(), &from, 0, &blend,
                                             ULW_ALPHA) != FALSE,
                         "Update desktop map");
            ++state().drawn_frames;
        }
        if (!shown) {
            ShowWindow(map.hwnd, SW_SHOWNOACTIVATE);
            shown = true;
        }
        if (frame.locked && cursor) {
            auto r = frame.button;
            RECT pos{origin.x + LONG(r.x), origin.y + LONG(r.y), LONG(r.w), LONG(r.h)};
            if (!IsWindowVisible(unlock.hwnd) || !EqualRect(&pos, &last_button)) {
                SetWindowPos(unlock.hwnd, HWND_TOPMOST, pos.left, pos.top, pos.right, pos.bottom,
                             SWP_SHOWWINDOW | SWP_NOACTIVATE);
                last_button = pos;
            }
        } else if (IsWindowVisible(unlock.hwnd))
            ShowWindow(unlock.hwnd, SW_HIDE);
    }
};

int run(display::Shared &link, HANDLE game, HANDLE stop) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = window_proc;
    wc.lpszClassName = L"EndfieldMap.CpuWindow";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    win32::check(RegisterClassW(&wc) != 0, "Register desktop map");
    Ui ui;
    Desktop desktop;
    if (!start(game))
        return 5;
    struct Stop {
        ~Stop() {
            presentation::stop();
        }
    } shutdown;
    std::jthread sync([&](std::stop_token token) { synchronize(token, link); });
    InterlockedExchange(&link.ready, 1);
    HANDLE waits[]{game, stop};
    using Clock = std::chrono::steady_clock;
    auto next = Clock::now();
    for (;;) {
        auto delay = std::chrono::ceil<std::chrono::milliseconds>(next - Clock::now()).count();
        auto result = MsgWaitForMultipleObjectsEx(2, waits, DWORD(std::max(0LL, delay)), QS_ALLINPUT,
                                                  MWMO_INPUTAVAILABLE);
        if (result == WAIT_FAILED)
            return 6;
        if (result == WAIT_OBJECT_0 || InterlockedCompareExchange(&link.stop, 0, 0))
            return 0;
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT)
                return 0;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (desktop.input.close)
            return 0;
        auto now = Clock::now();
        if (now < next)
            continue;
        SampleState sample;
        if (link.read(sample))
            publish(sample);
        Input input;
        HWND active = GetForegroundWindow();
        DWORD pid = 0;
        if (active)
            GetWindowThreadProcessId(active, &pid);
        input.foreground = pid == link.owner_pid && !IsIconic(active);
        POINT origin{GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN)};
        CURSORINFO cursor{sizeof(CURSORINFO)};
        input.cursor = input.foreground && GetCursorInfo(&cursor) && (cursor.flags & CURSOR_SHOWING);
        input.mouse = {cursor.ptScreenPos.x - origin.x, cursor.ptScreenPos.y - origin.y};
        input.wheel = std::exchange(desktop.input.wheel, 0.f);
        // An inactive window can miss the mouse-up after leaving its bounds.
        if (GetCapture() && !(GetAsyncKeyState(VK_LBUTTON) & 0x8000) &&
            !(GetAsyncKeyState(VK_RBUTTON) & 0x8000))
            ReleaseCapture();
        auto frame =
            ui.frame(GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN), input);
        desktop.present(frame, origin, input.cursor);
        InterlockedExchange(&link.frames, LONG(state().drawn_frames.load()));
        // Independent of game FPS. Sleep on messages and process exit even
        // while hidden, keeping shortcut polling responsive in the foreground.
        next = std::max(now + std::chrono::milliseconds(input.foreground ? 33 : 120),
                        Clock::now() + std::chrono::milliseconds(4));
    }
}
} // namespace
int display_main(std::span<const std::wstring> args) noexcept {
    if (args.size() != 5)
        return 2;
    try {
        win32::Handle handles[4];
        for (size_t i = 0; i < 4; ++i) {
            const auto &v = args[i + 1];
            if (v.empty() || v.find_first_not_of(L"0123456789") != std::wstring::npos)
                return 2;
            auto h = reinterpret_cast<HANDLE>(std::stoull(v));
            DWORD flags = 0;
            if (!GetHandleInformation(h, &flags))
                return 2;
            handles[i] = win32::Handle(h);
        }
        win32::Mapping mapping;
        mapping.p = MapViewOfFile(handles[0].h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(display::Shared));
        if (!mapping.p)
            return 2;
        auto &link = *static_cast<display::Shared *>(mapping.p);
        if (link.signature != display::magic || link.protocol != display::version ||
            link.size != sizeof(link) || !link.session)
            return 3;
        if (!link.owner_pid || GetProcessId(handles[3].h) != link.owner_pid ||
            WaitForSingleObject(handles[3].h, 0) != WAIT_TIMEOUT)
            return 4;
        return run(link, handles[3].h, handles[1].h);
    } catch (const std::exception &) {
        return 1;
    }
}
} // namespace endfield_map::presentation
