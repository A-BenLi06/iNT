#ifndef WINVER
#define WINVER 0x0a00
#endif
#include "desktop.hpp"
#include "files.hpp"
#include "pointer.hpp"
#include "clipboard.hpp"
#include "document.hpp"
#include <shobjidl.h>
#include <windowsx.h>
#include <atomic>
#include <condition_variable>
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

// The shell dialog belongs to the owner window's STA. File I/O stays on
// the guest worker, after the user confirms a selection.
struct DocumentDialog {
    HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOpenDialog* dialog = nullptr;
    IShellItem* item = nullptr;
    PWSTR path = nullptr;
    ~DocumentDialog() {
        CoTaskMemFree(path);
        if (item) item->Release();
        if (dialog) dialog->Release();
        if (SUCCEEDED(initialized)) CoUninitialize();
    }

    std::filesystem::path show(HWND owner, std::string_view types) {
        if (FAILED(initialized) || FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                                           IID_PPV_ARGS(&dialog)))) return {};
        FILEOPENDIALOGOPTIONS options{};
        if (FAILED(dialog->GetOptions(&options)) ||
            FAILED(dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST |
                                      FOS_NOCHANGEDIR | FOS_DONTADDTORECENT | FOS_NODEREFERENCELINKS))) return {};
        std::wstring pattern;
        if (!types.empty()) {
            pattern = L"*.";
            for (char c : types) {
                if (c == ';') pattern += L";*.";
                else pattern += wchar_t(c);
            }
            COMDLG_FILTERSPEC filter{pattern.c_str(), pattern.c_str()};
            if (FAILED(dialog->SetFileTypes(1, &filter))) return {};
        }
        if (FAILED(dialog->Show(owner)) || FAILED(dialog->GetResult(&item)) ||
            FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return {};
        return path;
    }
};

struct Desktop {
    static constexpr wchar_t className[] = L"iUWP.Desktop";
    HINSTANCE instance = GetModuleHandleW(nullptr);
    HWND window = nullptr;
    ATOM registration = 0;
    DPI_AWARENESS_CONTEXT previousDpi = nullptr;
    HANDLE changed = nullptr;
    PointerQueue pointers;
    std::atomic<uint64_t> focusSession{0};
    char16_t highSurrogate = 0;
    Frame image{};
    std::mutex mutex;
    std::condition_variable picked;
    std::optional<std::string> request;
    std::filesystem::path selected;
    Frame pending{};
    std::atomic<bool> closing{false}, finished{false};
    SceneVisibility scene;
    bool usesUIKit = false;
    std::atomic<uint64_t> closeDeadline{0};
    std::exception_ptr guestError, windowError;
    int status = 0;
    std::thread worker;

    void stopWorker() {
        {
            std::lock_guard lock(mutex);
            closing = true;
        }
        picked.notify_all();
        if (worker.joinable()) worker.join();
    }
    ~Desktop() {
        stopWorker();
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
        highSurrogate = 0;
        if (auto id = pointers.contact()) pointers.push(IUWP_POINTER_CANCEL, *id);
        if (GetCapture() == window) ReleaseCapture();
    }

    void mouse(UINT message, WPARAM buttons, LPARAM location) {
        if (finished || image.bgra.empty()) return;
        bool press = message == WM_LBUTTONDOWN;
        bool active = pointers.contact().has_value();
        if ((press && active) || (!press && !active)) return;
        highSurrogate = 0;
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

    bool shortcut(WPARAM vk, LPARAM flags) {
        if (finished || image.bgra.empty() || GetFocus() != window ||
            !(GetKeyState(VK_CONTROL) & 0x8000) || (GetKeyState(VK_MENU) & 0x8000) ||
            (GetKeyState(VK_SHIFT) & 0x8000)) return false;
        uint32_t key;
        switch (vk) {
        case 'A': key = IUWP_KEY_SELECT_ALL; break;
        case 'C': key = IUWP_KEY_COPY; break;
        case 'X': key = IUWP_KEY_CUT; break;
        case 'V': key = IUWP_KEY_PASTE; break;
        default: return false;
        }
        highSurrogate = 0;
        if (flags & (1u << 30)) return true; // Don't repeat a destructive edit.
        if (key == IUWP_KEY_SELECT_ALL) return pointers.pushKey(key);

        // A slow guest may handle this shortcut after the user changes focus
        // or copies something in another app. Bind access to the initiating
        // session and clipboard version. An earlier local copy in this same
        // queue may also have completed in the meantime.
        auto current = [this, hwnd = window, session = focusSession.load(),
                        sequence = GetClipboardSequenceNumber()]() -> std::optional<DWORD> {
            if (closing || focusSession != session || GetForegroundWindow() != hwnd) return {};
            DWORD now = GetClipboardSequenceNumber();
            if (now != sequence && GetClipboardOwner() != hwnd) return {};
            return now;
        };
        ClipboardAction action;
        if (key == IUWP_KEY_PASTE) {
            action.paste = [current, hwnd = window]() -> std::optional<std::u16string> {
                if (auto sequence = current()) return readClipboard(hwnd, *sequence);
                return {};
            };
        } else {
            action.copy = [current, hwnd = window](std::u16string_view text) {
                auto sequence = current();
                return sequence && writeClipboard(hwnd, text, *sequence);
            };
        }
        return pointers.pushKey(key, {}, std::move(action));
    }

    void character(UINT message, WPARAM value, LPARAM flags) {
        auto high = std::exchange(highSurrogate, char16_t{});
        if (finished || image.bgra.empty()) return;
        uint32_t key = IUWP_KEY_TEXT;
        char16_t units[2]{};
        size_t length = 0;
        if (value == VK_BACK) key = IUWP_KEY_DELETE;
        else if (value == VK_RETURN || value == '\n') key = IUWP_KEY_RETURN;
        else if (value == VK_ESCAPE) key = IUWP_KEY_ESCAPE;
        else if (value < 0x20 || (value >= 0x7f && value <= 0x9f)) return;
        else if (message == WM_UNICHAR) {
            if (value > 0x10ffff || IS_HIGH_SURROGATE(value) || IS_LOW_SURROGATE(value)) return;
            if (value <= 0xffff) units[length++] = char16_t(value);
            else {
                value -= 0x10000;
                units[length++] = char16_t(HIGH_SURROGATE_START + (value >> 10));
                units[length++] = char16_t(LOW_SURROGATE_START + (value & 0x3ff));
            }
        } else {
            if (value > 0xffff) return;
            if (IS_HIGH_SURROGATE(value)) {
                highSurrogate = char16_t(value);
                return;
            }
            if (IS_LOW_SURROGATE(value)) {
                if (!high) return;
                units[length++] = high;
            }
            units[length++] = char16_t(value);
        }
        auto repeats = std::max(1u, unsigned(LOWORD(flags)));
        for (unsigned i = 0; i < repeats; ++i)
            if (!pointers.pushKey(key, {units, length})) break;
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
            case WM_KEYDOWN:
                if (self->shortcut(w, l)) return 0;
                break;
            // Let the default IME window manage composition. WM_IME_CHAR
            // delivers committed UTF-16 to this Unicode window exactly once.
            case WM_CHAR: case WM_IME_CHAR: case WM_UNICHAR:
                if (message == WM_UNICHAR && w == UNICODE_NOCHAR) return TRUE;
                self->character(message, w, l);
                return 0;
            // DefWindowProc also promotes the primary touchscreen contact to
            // these mouse messages, avoiding a second copy of the same gesture.
            case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_MOUSEMOVE:
                self->mouse(message, w, l);
                return 0;
            case WM_CLOSE:
                if (self->usesUIKit && !self->image.bgra.empty() && !self->finished) {
                    // The window goes away immediately. Give UIKit a bounded
                    // interval to deliver scene callbacks and finish saving.
                    self->closeDeadline = GetTickCount64() + 12000;
                    self->scene.close();
                }
                [[fallthrough]];
            case WM_KILLFOCUS:
                ++self->focusSession;
                [[fallthrough]];
            case WM_CAPTURECHANGED: case WM_CANCELMODE:
                self->cancelContact();
                break;
            case WM_SIZE:
                self->cancelContact();
                self->scene.show(w != SIZE_MINIMIZED);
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
        paths.pollInput = [this] { return pointers.pollInput(); };
        if (!paths.home.empty() && !paths.runtime.empty()) {
            paths.pickDocument = [this, home = paths.home]
                                 (std::optional<std::string_view> types) -> std::optional<std::string> {
                if (!types) return {};
                std::unique_lock lock(mutex);
                if (closing || request) return {};
                request.emplace(*types);
                SetEvent(changed);
                picked.wait(lock, [this] { return closing || !request; });
                if (closing) return {};
                auto path = std::exchange(selected, {});
                lock.unlock();
                return stageDocument(home, path, *types, [this] { return closing.load(); });
            };
        }
        usesUIKit = !paths.runtime.empty();
        if (usesUIKit) paths.visibility = &scene;
        paths.cancelled = [this] { return closing && GetTickCount64() >= closeDeadline; };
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
                std::optional<std::string> types;
                {
                    std::lock_guard lock(mutex);
                    std::swap(next, pending);
                    types = request;
                }
                if (!next.bgra.empty()) {
                    if (image.bgra.empty()) KillTimer(window, 1);
                    if (next.width != image.width || next.height != image.height) cancelContact();
                    image = std::move(next);
                    InvalidateRect(window, nullptr, FALSE);
                    UpdateWindow(window);
                }
                if (types) {
                    std::filesystem::path choice;
                    if (!closing && GetForegroundWindow() == window) {
                        cancelContact();
                        choice = DocumentDialog{}.show(window, *types);
                    }
                    {
                        std::lock_guard lock(mutex);
                        selected = std::move(choice);
                        request.reset();
                    }
                    picked.notify_one();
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
        stopWorker();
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
