#ifndef WINVER
#define WINVER 0x0a00
#endif
#include "desktop.hpp"
#include "files.hpp"
#include "pointer.hpp"
#include <windowsx.h>
#include <atomic>
#include <exception>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace iuwp {
namespace {
[[noreturn]] void winError(const char* operation) {
    throw std::system_error(int(GetLastError()), std::system_category(), operation);
}

struct Desktop {
    static constexpr wchar_t className[] = L"iUWP.Desktop";
    HINSTANCE instance = GetModuleHandleW(nullptr);
    HWND window = nullptr;
    ATOM registration = 0;
    DPI_AWARENESS_CONTEXT previousDpi = nullptr;
    HANDLE changed = nullptr;
    PointerQueue pointers;
    Frame image{};
    std::mutex mutex;
    Frame pending{};
    std::atomic<bool> closing{false}, finished{false};
    std::exception_ptr guestError, windowError;
    int status = 0;
    std::thread worker;

    ~Desktop() {
        closing = true;
        if (worker.joinable()) worker.join();
        if (window) DestroyWindow(window);
        if (registration) UnregisterClassW(className, instance);
        if (changed) CloseHandle(changed);
        if (previousDpi) SetThreadDpiAwarenessContext(previousDpi);
    }

    // Both painting and hit testing use the same integer destination rectangle.
    RECT viewport() const {
        RECT client{};
        GetClientRect(window, &client);
        if (!client.right || !client.bottom || image.bgra.empty()) return {};
        auto scale = std::min(double(client.right) / image.width, double(client.bottom) / image.height);
        LONG w = std::max(1L, std::lround(image.width * scale));
        LONG h = std::max(1L, std::lround(image.height * scale));
        LONG x = (client.right - w) / 2, y = (client.bottom - h) / 2;
        return {x, y, x + w, y + h};
    }

    void paint() {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(window, &ps);
        if (image.bgra.empty()) {
            // A cold dyld launch can take several seconds. Keep the client
            // responsive and show activity until the first guest frame.
            RECT client{};
            GetClientRect(window, &client);
            FillRect(dc, &ps.rcPaint, GetSysColorBrush(COLOR_WINDOW));
            auto dpi = GetDpiForWindow(window);
            LONG width = std::min(client.right / 2, LONG(MulDiv(160, dpi, USER_DEFAULT_SCREEN_DPI)));
            LONG height = MulDiv(3, dpi, USER_DEFAULT_SCREEN_DPI);
            LONG x = (client.right - width) / 2, y = (client.bottom - height) / 2;
            RECT track{x, y, x + width, y + height};
            FillRect(dc, &track, GetSysColorBrush(COLOR_3DFACE));
            int phase = int(GetTickCount64() % 2000);
            track.left += MulDiv(width * 3 / 4, std::min(phase, 2000 - phase), 1000);
            track.right = track.left + width / 4;
            FillRect(dc, &track, GetSysColorBrush(COLOR_HIGHLIGHT));
            EndPaint(window, &ps);
            return;
        }
        auto r = viewport();
        if (!IsRectEmpty(&r)) {
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            info.bmiHeader.biWidth = LONG(image.width);
            info.bmiHeader.biHeight = -LONG(image.height); // top-down BGRA
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            SetStretchBltMode(dc, HALFTONE);
            SetBrushOrgEx(dc, 0, 0, nullptr);
            // Premultiplied RGB is already composited over black.
            StretchDIBits(dc, r.left, r.top, r.right - r.left, r.bottom - r.top,
                          0, 0, int(image.width), int(image.height), image.bgra.data(),
                          &info, DIB_RGB_COLORS, SRCCOPY);
            ExcludeClipRect(dc, r.left, r.top, r.right, r.bottom);
        }
        FillRect(dc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        EndPaint(window, &ps);
    }

    void cancelContact() {
        if (auto id = pointers.contact()) pointers.push(IUWP_POINTER_CANCEL, *id);
        if (GetCapture() == window) ReleaseCapture();
    }

    void mouse(UINT message, WPARAM buttons, LPARAM location) {
        if (finished || image.bgra.empty()) return;
        bool press = message == WM_LBUTTONDOWN;
        bool active = pointers.contact().has_value();
        if ((press && active) || (!press && !active)) return;
        if (message == WM_MOUSEMOVE && !(buttons & MK_LBUTTON)) return cancelContact();
        auto r = viewport();
        LONG w = r.right - r.left, h = r.bottom - r.top;
        auto p = mapPointer(w, h, w, h, GET_X_LPARAM(location) - r.left,
                            GET_Y_LPARAM(location) - r.top, !press);
        if (!p) return cancelContact();
        if (press) {
            SetCapture(window);
            if (GetCapture() != window) return;
        }
        auto phase = press ? IUWP_POINTER_DOWN : message == WM_LBUTTONUP ? IUWP_POINTER_UP : IUWP_POINTER_MOVE;
        if (!pointers.push(phase, 1, *p) || phase == IUWP_POINTER_UP) ReleaseCapture();
    }

    static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM w, LPARAM l) noexcept {
        auto self = reinterpret_cast<Desktop*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<Desktop*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            self->window = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, LONG_PTR(self));
        }
        if (self) try {
            switch (message) {
            case WM_ERASEBKGND: return 1;
            case WM_TIMER:
                if (self->image.bgra.empty()) InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            case WM_PAINT: self->paint(); return 0;
            // DefWindowProc also promotes the primary touchscreen contact to
            // these mouse messages, avoiding a second copy of the same gesture.
            case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_MOUSEMOVE:
                self->mouse(message, w, l);
                return 0;
            case WM_CAPTURECHANGED: case WM_CANCELMODE: case WM_KILLFOCUS: case WM_CLOSE:
                self->cancelContact();
                break;
            case WM_SIZE:
                self->cancelContact();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            case WM_DPICHANGED: {
                auto r = reinterpret_cast<RECT*>(l);
                SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                return 0;
            }
            case WM_NCDESTROY:
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
                self->window = nullptr;
                self->closing = true;
                SetEvent(self->changed);
                break;
            }
        } catch (...) {
            self->windowError = std::current_exception();
            self->closing = true;
            SetEvent(self->changed);
            return 0;
        }
        return DefWindowProcW(hwnd, message, w, l);
    }

    void create(std::wstring_view title, Display& display) {
        previousDpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        if (!previousDpi) winError("set desktop DPI awareness");
        changed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!changed) winError("create desktop event");
        WNDCLASSW wc{};
        wc.lpfnWndProc = procedure;
        wc.hInstance = instance;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = className;
        registration = RegisterClassW(&wc);
        if (!registration) winError("register desktop window");
        auto dpi = GetDpiForSystem();
        auto scale = double(dpi) / USER_DEFAULT_SCREEN_DPI;
        if (!display.available()) display = {390, 844, float(scale)};
        RECT work{}, border{};
        constexpr DWORD style = WS_OVERLAPPEDWINDOW;
        if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0) ||
            !AdjustWindowRectExForDpi(&border, style, FALSE, 0, dpi)) winError("size desktop window");
        auto dx = border.right - border.left, dy = border.bottom - border.top;
        int width = work.right - work.left, height = work.bottom - work.top;
        scale = std::min({scale, (width - dx) / double(display.width), (height - dy) / double(display.height)});
        if (!(scale > 0)) throw std::runtime_error("desktop work area is too small");
        int w = int(std::lround(display.width * scale) + dx);
        int h = int(std::lround(display.height * scale) + dy);
        if (!CreateWindowExW(0, className, std::wstring(title).c_str(), style,
                work.left + (width - w) / 2, work.top + (height - h) / 2, w, h,
                nullptr, nullptr, instance, this)) winError("create desktop window");
        SetTimer(window, 1, 50, nullptr);
        ShowWindow(window, SW_SHOW);
        UpdateWindow(window);
    }

    void submit(Frame frame) {
        uint64_t pixels = uint64_t(frame.width) * frame.height;
        if (!pixels || pixels > UINT32_MAX / 4 || frame.bgra.size() != pixels * 4)
            throw std::runtime_error("invalid desktop frame");
        {
            std::lock_guard lock(mutex);
            std::swap(pending, frame);
        }
        SetEvent(changed);
    }

    int run(Mounts paths, std::function<int(const Mounts&)> guest) {
        paths.present = [this](Frame frame) { submit(std::move(frame)); };
        paths.pollPointer = [this] { return pointers.poll(); };
        paths.cancelled = [this] { return closing.load(); };
        paths.interactive = true;
        worker = std::thread([this, paths = std::move(paths), guest = std::move(guest)] {
            try { status = guest(paths); }
            catch (...) { guestError = std::current_exception(); }
            finished = true;
            SetEvent(changed);
        });
        while (!closing) {
            auto result = MsgWaitForMultipleObjectsEx(1, &changed, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (result == WAIT_FAILED) winError("wait for desktop events");
            if (closing) break; // A synchronous close may have destroyed the HWND during the wait.
            if (result == WAIT_OBJECT_0) {
                // Read completion before taking the frame. A guest finishing
                // later will wake us again, even if its last frame was taken.
                bool done = finished.load();
                Frame next{};
                {
                    std::lock_guard lock(mutex);
                    std::swap(next, pending);
                }
                if (!next.bgra.empty()) {
                    if (image.bgra.empty()) KillTimer(window, 1);
                    if (next.width != image.width || next.height != image.height) cancelContact();
                    image = std::move(next);
                    InvalidateRect(window, nullptr, FALSE);
                    UpdateWindow(window);
                }
                if (done) {
                    cancelContact();
                    if (guestError || status || image.bgra.empty()) break;
                }
            }
            MSG msg;
            while (!closing && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) { closing = true; break; }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        closing = true;
        worker.join();
        if (windowError) std::rethrow_exception(windowError);
        if (guestError) std::rethrow_exception(guestError);
        return status;
    }
};
} // namespace

int runDesktop(std::wstring_view title, Mounts paths, std::function<int(const Mounts&)> runGuest) {
    Desktop desktop;
    desktop.create(title, paths.display);
    return desktop.run(std::move(paths), std::move(runGuest));
}
} // namespace iuwp
