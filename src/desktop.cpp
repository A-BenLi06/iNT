#ifndef WINVER
#define WINVER 0x0a00
#endif
#include "desktop.hpp"
#include "files.hpp"
#include "window_pointer.hpp"
#include "clipboard.hpp"
#include "document.hpp"
#include "document_dialog.hpp"
#include "document_drop.hpp"
#include "window_compositor.hpp"
#include "composition_layers.hpp"
#include <imm.h>
#include <atomic>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <system_error>
#include <thread>
#include <utility>

namespace iuwp {
namespace {
[[noreturn]] void winError(const char* operation) {
    throw std::system_error(int(GetLastError()), std::system_category(), operation);
}

// Use the same volume/file identity scheme as record locks. Two libraries
// may install the same identifier, and an update replaces the bundle path.
std::wstring windowKey(const wchar_t* home) {
    HANDLE dir = CreateFileW(home, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (dir == INVALID_HANDLE_VALUE) winError("open application data directory");
    FILE_ID_INFO id{};
    bool ok = GetFileInformationByHandleEx(dir, FileIdInfo, &id, sizeof id);
    DWORD error = GetLastError();
    CloseHandle(dir);
    if (!ok) throw std::system_error(int(error), std::system_category(), "identify application data");
    std::wstring key = L"iUWP.App." + std::to_wstring(id.VolumeSerialNumber) + L".";
    constexpr wchar_t hex[] = L"0123456789abcdef";
    for (auto b : id.FileId.Identifier) {
        key += hex[b >> 4];
        key += hex[b & 15];
    }
    return key;
}

// One guest per host process. Set the identity before creating any window,
// so owned dialogs and the top-level window share the shortcut's group.
void setTaskbarIdentity(const std::wstring& key, bool trace) {
    static const HMODULE shell = LoadLibraryExW(L"shell32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!shell) return;
    using SetId = HRESULT(WINAPI*)(PCWSTR);
    using GetId = HRESULT(WINAPI*)(PWSTR*);
    auto set = std::bit_cast<SetId>(GetProcAddress(shell, "SetCurrentProcessExplicitAppUserModelID"));
    if (set && SUCCEEDED(set(key.c_str())) && trace) {
        auto get = std::bit_cast<GetId>(GetProcAddress(shell, "GetCurrentProcessExplicitAppUserModelID"));
        PWSTR actual = nullptr;
        if (get && SUCCEEDED(get(&actual)) && actual)
            std::fprintf(stderr, "desktop app-id=%ls\n", actual);
        CoTaskMemFree(actual);
    }
}

struct Desktop {
    static constexpr wchar_t className[] = L"iUWP.Desktop";
    HINSTANCE instance = GetModuleHandleW(nullptr);
    HWND window = nullptr;
    std::wstring title;
    std::optional<DocumentDropRegistration> documentDrop;
    std::wstring key;
    std::filesystem::path iconPath;
    HICON largeIcon = nullptr, smallIcon = nullptr;
    HANDLE owner = nullptr;
    ATOM registration = 0;
    DPI_AWARENESS_CONTEXT previousDpi = nullptr;
    HANDLE changed = nullptr;
    HANDLE wheelTimer = nullptr;
    bool wheelArmed = false, wheelFallback = false, frameTiming = false;
    PointerQueue pointers;
    std::atomic<uint64_t> focusSession{0};
    uint64_t pendingFocus = 0;
    struct ImePlacement {
        HIMC context;
        HKL layout;
        std::optional<CANDIDATEFORM> candidate;
        COMPOSITIONFORM composition{CFS_DEFAULT, {}, {}};
        std::optional<RECT> candidateArea;
        std::optional<RECT> compositionArea;
    };
    std::optional<ImePlacement> imePlacement;
    bool placingIme = false;
    bool resetImeWhenPlaced = false;
    char16_t highSurrogate = 0;
    bool trace = false;
    WindowCompositor compositor;
    CompositionLayers composition;
    Frame image{};
    std::mutex mutex;
    std::condition_variable picked;
    struct PickerRequest { std::string types; bool multiple; };
    std::optional<PickerRequest> request;
    std::vector<std::filesystem::path> selected;
    Frame pending{};
    // The guest worker polls and submits serially. Publish the number of
    // wheel events consumed with the frame, even if another frame replaces
    // it before the HWND thread wakes up.
    uint64_t polledWheels = 0, pendingWheels = 0, shownWheels = 0;
    std::atomic<bool> closing{false}, finished{false};
    SceneVisibility scene;
    bool usesUIKit = false;
    bool localPasteboard = false;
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
        if (largeIcon) DestroyIcon(largeIcon);
        if (smallIcon) DestroyIcon(smallIcon);
        if (registration) UnregisterClassW(className, instance);
        if (wheelTimer) CloseHandle(wheelTimer);
        if (changed) CloseHandle(changed);
        if (previousDpi) SetThreadDpiAwarenessContext(previousDpi);
        if (owner) {
            ReleaseMutex(owner);
            CloseHandle(owner);
        }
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

    void resetImePlacement() {
        // IMM notifies the window synchronously. A nested focus loss must
        // also restore any override the active call succeeds in writing.
        if (placingIme) {
            resetImeWhenPlaced = true;
            return;
        }
        auto saved = std::exchange(imePlacement, {});
        if (!saved || !window) return;
        auto context = ImmGetContext(window);
        if (!context) return;
        if (context == saved->context && GetKeyboardLayout(0) == saved->layout) {
            bool composition = !saved->compositionArea || ImmSetCompositionWindow(context, &saved->composition);
            bool candidate = !saved->candidateArea || ImmSetCandidateWindow(context, &*saved->candidate);
            if (trace && (saved->compositionArea || saved->candidateArea)) {
                std::fputs(composition && candidate ? "desktop IME caret restored\n" :
                           "desktop IME caret restore unavailable\n", stderr);
            }
        }
        ImmReleaseContext(window, context);
    }

    void placeIme() {
        if (placingIme) return;
        if (!window || !image.imeCaret || window != GetFocus() || window != GetForegroundWindow() ||
            IsIconic(window) || closing) {
            resetImePlacement();
            return;
        }
        auto box = viewport();
        if (box.left == box.right || box.top == box.bottom) {
            resetImePlacement();
            return;
        }
        const auto& caret = *image.imeCaret;
        double width = box.right - box.left, height = box.bottom - box.top;
        RECT area{box.left + LONG(std::floor(caret.left * width)), box.top + LONG(std::floor(caret.top * height)),
                  box.left + LONG(std::ceil(caret.right * width)), box.top + LONG(std::ceil(caret.bottom * height))};
        auto target = window;
        auto context = ImmGetContext(target);
        if (!context) return;
        placingIme = true;
        auto layout = GetKeyboardLayout(0);
        if (ImmGetOpenStatus(context)) {
            if (!imePlacement || context != imePlacement->context || layout != imePlacement->layout) {
                ImePlacement saved{context, layout};
                COMPOSITIONFORM composition{CFS_DEFAULT, {}, {}};
                if (ImmGetCompositionWindow(context, &composition)) saved.composition = composition;
                imePlacement = saved;
            }
            auto& placement = *imePlacement;
            if (!placement.candidate) {
                CANDIDATEFORM old{};
                if (ImmGetCandidateWindow(context, 0, &old)) placement.candidate = old;
            }
            bool placeComposition = !placement.compositionArea || !EqualRect(&area, &*placement.compositionArea);
            bool placeCandidate = placement.candidate &&
                (!placement.candidateArea || !EqualRect(&area, &*placement.candidateArea));
            if (placeComposition || placeCandidate) {
                COMPOSITIONFORM composition{CFS_POINT, {area.left, area.bottom}, {}};
                CANDIDATEFORM candidate{0, CFS_EXCLUDE, {area.left, area.top}, area};
                if (placeComposition && ImmSetCompositionWindow(context, &composition))
                    placement.compositionArea = area;
                if (placeCandidate && ImmSetCandidateWindow(context, &candidate))
                    placement.candidateArea = area;
                if (trace) std::fprintf(stderr, "desktop IME caret %ld,%ld,%ld,%ld composition=%d candidate=%d\n",
                                        area.left, area.top, area.right, area.bottom,
                                        placement.compositionArea && EqualRect(&area, &*placement.compositionArea),
                                        placement.candidateArea && EqualRect(&area, &*placement.candidateArea));
            }
        }
        ImmReleaseContext(target, context);
        placingIme = false;
        if (std::exchange(resetImeWhenPlaced, false)) resetImePlacement();
    }

    // The guest worker publishes the last consumed position with its frame.
    // Contact IDs can be reused, so distinguish consecutive presses too.
    struct DragSample {
        uint64_t press = 0;
        IuwpPointer point{};
        void consume(IuwpPointer p) {
            if (p.phase == IUWP_POINTER_DOWN) ++press;
            point = p;
        }
    };
    DragSample polledDrag, pendingDrag;
    uint64_t currentPress = 0;
    PointerPosition latestPoint{};
    std::optional<PointerPosition> listStart;
    ComposedPan composedPan;
    bool asyncList = false, coveredMove = false;
    int shift = 0;
    struct WheelMotion {
        int from;
        double target, base;
        WheelBatch batch;
        PointerPosition point;
        std::chrono::steady_clock::time_point start;
    };
    std::optional<WheelMotion> wheelMotion;

    void setShift(int value) {
        if (shift == value) return;
        shift = value;
        InvalidateRect(window, nullptr, FALSE);
    }
    void stopWheelClock() {
        if (wheelArmed) CancelWaitableTimer(wheelTimer);
        if (wheelFallback) KillTimer(window, 3);
        wheelArmed = wheelFallback = false;
    }
    void endPreview() {
        composedPan.reset();
        coveredMove = false;
        listStart.reset();
        if (!wheelMotion && !shift) return;
        if (wheelMotion) {
            stopWheelClock();
            wheelMotion.reset();
        }
        KillTimer(window, 2);
        setShift(0);
    }
    static double wheelTarget(const Frame& frame, double previous, float delta) {
        const auto& list = frame.list;
        int limit = int(list.bottom - list.top) / 12;
        return std::clamp(previous - delta * frame.height,
                          -double(std::min(limit, int(list.up))),
                          double(std::min(limit, int(list.down))));
    }
    bool keepWheelPreview(const Frame& next, uint64_t wheels) {
        // A previous layout refresh may land while the next detent is
        // still queued. Apply its pixels without snapping the list back.
        const auto& a = image.list;
        const auto& b = next.list;
        if (!wheelMotion || image.width != next.width || image.height != next.height) return false;
        if (wheels == shownWheels)
            return a.top == b.top && a.bottom == b.bottom && a.up == b.up && a.down == b.down;
        // A new frame incorporated earlier detents but not the last batch.
        // Rebase only one known batch at the same target. The title may
        // have collapsed, changing both the viewport and available travel.
        auto& motion = *wheelMotion;
        float y = motion.point.y * next.height;
        if (motion.batch.sequence != wheels + 1 || y < b.top || y >= b.bottom) return false;
        motion.base = 0;
        motion.target = wheelTarget(next, motion.base, motion.batch.delta);
        if (!motion.target) return false;
        stopWheelClock();
        // Do not interpolate from the previous frame after rebasing.
        motion.from = int(std::lround(motion.target));
        setShift(motion.from);
        return true;
    }
    bool continueDrag(const Frame& next, const DragSample& drag) {
        if (!listStart || (!next.list.up && !next.list.down)) return false;
        // A refresh from before DOWN can only preserve the same viewport.
        if (drag.press != currentPress)
            return image.width == next.width && image.height == next.height &&
                   image.list.top == next.list.top && image.list.bottom == next.list.bottom &&
                   image.list.up == next.list.up && image.list.down == next.list.down;
        if (drag.point.phase != IUWP_POINTER_DOWN && drag.point.phase != IUWP_POINTER_MOVE)
            return false;
        // Rebase to the guest's position, never apply its movement twice.
        // Normalized coordinates also work on half-size live pan frames.
        listStart = PointerPosition{drag.point.x, drag.point.y};
        return true;
    }
    void advanceWheel() {
        if (!wheelMotion) return; // a timer message may already be queued
        using namespace std::chrono;
        const auto& motion = *wheelMotion;
        auto elapsed = duration<double, std::milli>(steady_clock::now() - motion.start).count();
        // Show the first of nine steps immediately. Anchor subsequent
        // deadlines to the input time so late paints cannot accumulate drift.
        constexpr double interval = 1000. / 60;
        double left = std::max(0., 1. - (elapsed + interval) / (9 * interval));
        int target = int(std::lround(motion.target));
        setShift(int(std::lround(target + (motion.from - target) * left * left)));
        if (shift == target) {
            // Even a zero shift may reverse a wheel frame still being drawn.
            // Keep the batch until its frame or the safety timeout arrives.
            stopWheelClock();
            return;
        }
        if (wheelFallback) return;
        if (wheelTimer) {
            double next = (std::floor(elapsed / interval) + 1) * interval;
            LARGE_INTEGER due{};
            due.QuadPart = -LONGLONG(std::ceil((next - elapsed) * 10000.)); // relative 100 ns units
            wheelArmed = SetWaitableTimer(wheelTimer, &due, 0, nullptr, nullptr, FALSE) != FALSE;
            if (wheelArmed) return;
        }
        wheelFallback = SetTimer(window, 3, 15, nullptr) != 0;
        if (!wheelFallback) setShift(target);
    }
    void preview(unsigned phase, PointerPosition point) {
        const auto& list = image.list;
        latestPoint = point;
        if (phase == IUWP_POINTER_DOWN) {
            ++currentPress;
            endPreview();
            float y = point.y * image.height;
            if (y >= list.top && y < list.bottom && point.x > .08f && point.x < .92f)
                listStart = point;
            return;
        }
        if (!listStart) return;
        int dy = std::lround((point.y - listStart->y) * image.height);
        int dx = std::lround((point.x - listStart->x) * image.width);
        if (std::abs(dx) > 8 && std::abs(dx) >= std::abs(dy)) return endPreview();
        int limit = int(list.bottom - list.top) / 12;
        int delta = std::clamp(dy, -std::min(limit, int(list.up)), std::min(limit, int(list.down)));
        if (std::abs(dy) < 10) delta = 0;
        if (asyncList) {
            coveredMove = phase == IUWP_POINTER_MOVE && delta && delta == dy;
            if (!coveredMove) composedPan.reset();
            else if (shift == delta && !composedPan.frameFor(currentPress))
                InvalidateRect(window, nullptr, FALSE);
        }
        setShift(delta);
        if (phase == IUWP_POINTER_UP) {
            listStart.reset();
            if (shift && !SetTimer(window, 2, 1200, nullptr)) endPreview();
        }
    }

    void drawClient(HDC dc, const RECT& area) {
        Frame flattened;
        if (composition.enabled && image.layers > 1) {
            // The paint/print fallback cannot consume the retained visual tree.
            flattened = image;
            flattened.flatten();
        } else compositor.flatten(image);
        const auto& frame = flattened.bgra.empty() ? image : flattened;
        if (image.bgra.empty()) {
            // A cold dyld launch can take several seconds. Keep the client
            // responsive and show activity until the first guest frame.
            RECT client{};
            GetClientRect(window, &client);
            FillRect(dc, &area, GetSysColorBrush(COLOR_WINDOW));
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
            return;
        }
        auto r = viewport();
        if (!IsRectEmpty(&r)) {
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            info.bmiHeader.biWidth = LONG(frame.width);
            info.bmiHeader.biHeight = -LONG(frame.height); // top-down BGRA
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            SetStretchBltMode(dc, HALFTONE);
            SetBrushOrgEx(dc, 0, 0, nullptr);
            // For GDI and PrintWindow, translate just the clipped band in
            // a temporary copy. Never feed a preview back into the cache.
            const auto* pixels = frame.bgra.data();
            std::vector<uint8_t> previewPixels;
            if (shift) {
                previewPixels = frame.bgra;
                size_t pitch = size_t(frame.width) * 4;
                auto edge = frame.edgeBand(shift);
                for (int y = int(frame.list.top); y < int(frame.list.bottom); ++y) {
                    auto row = previewPixels.data() + y * pitch;
                    int src = y - shift;
                    if (src >= int(frame.list.top) && src < int(frame.list.bottom))
                        std::memcpy(row, pixels + src * pitch, pitch);
                    else if (y >= edge.destination && y < edge.destination + edge.rows)
                        std::memcpy(row, frame.edges.data() + (edge.source + y - edge.destination) * pitch, pitch);
                    else for (size_t x = 0; x < pitch; x += 4)
                        std::memcpy(row + x, pixels + frame.list.top * pitch, 4);
                }
                pixels = previewPixels.data();
            }
            // Premultiplied RGB is already composited over black.
            StretchDIBits(dc, r.left, r.top, r.right - r.left, r.bottom - r.top,
                          0, 0, int(frame.width), int(frame.height), pixels,
                          &info, DIB_RGB_COLORS, SRCCOPY);
            ExcludeClipRect(dc, r.left, r.top, r.right, r.bottom);
        }
        FillRect(dc, &area, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    }

    void paint() {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(window, &ps);
        const auto bounds = viewport();
        bool composed = dc && composition.paint(window, bounds, image, shift, trace);
        if (asyncList) composedPan.painted(currentPress, image, shift, composed && coveredMove);
        if (!composed) composition.hide(trace);
        bool hardware = !composed && dc && compositor.paint(window, dc, bounds, image, shift);
        if (trace && shift) {
            std::fprintf(stderr, "desktop list preview shift=%d\n", shift);
            if (composed && composition.committedFrame()) {
                auto timestamp = std::chrono::steady_clock::now().time_since_epoch();
                std::fprintf(stderr, "desktop DirectComposition preview commit=%lld shift=%d upload=%zu\n",
                    (long long)std::chrono::duration_cast<std::chrono::microseconds>(timestamp).count(),
                    shift, composition.uploadBytes());
            }
        }
        if (trace && !image.bgra.empty())
            std::fprintf(stderr, "desktop paint %ux%u layers=%u backend=%s upload=%zu\n",
                         image.width, image.height, image.layers, composed ? "dcomp" : hardware ? "d2d" : "cpu",
                         composed ? composition.uploadBytes() : hardware ? compositor.uploadBytes() : 0);
        if (trace && image.retainedFrame)
            std::fprintf(stderr, "desktop retained frame=%u base=%u changed=%llx\n",
                         image.retainedFrame, image.retainedBase,
                         static_cast<unsigned long long>(image.changedLayers));
        if (composed) FillRect(dc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        else if (dc && !hardware) drawClient(dc, ps.rcPaint);
        EndPaint(window, &ps);
        if (frameTiming && wheelMotion) {
            auto elapsed = std::chrono::steady_clock::now() - wheelMotion->start;
            std::fprintf(stderr, "iUWPWheel %lld %d\n",
                (long long)std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count(), shift);
        }
    }

    void printClient(HDC dc) {
        // Keep the caller's clip region, brush origin and stretch mode intact.
        // Printing a complete snapshot must not validate a pending WM_PAINT.
        RECT client{};
        if (!dc || !GetClientRect(window, &client)) return;
        int saved = SaveDC(dc);
        if (saved) {
            drawClient(dc, client);
            RestoreDC(dc, saved);
        }
    }

    void cancelContact() {
        highSurrogate = 0;
        if (auto id = pointers.contact()) {
            endPreview();
            pointers.push(IUWP_POINTER_CANCEL, *id);
        }
        if (GetCapture() == window) ReleaseCapture();
    }

    void wheel(WPARAM buttons, LPARAM location) {
        if (!usesUIKit || finished || closing || image.bgra.empty() ||
            (GET_KEYSTATE_WPARAM(buttons) & (MK_CONTROL | MK_SHIFT | MK_LBUTTON))) return;
        const auto& list = image.list;
        POINT pos{GET_X_LPARAM(location), GET_Y_LPARAM(location)};
        if (!ScreenToClient(window, &pos)) return;
        auto r = viewport();
        LONG w = r.right - r.left, h = r.bottom - r.top;
        auto point = mapPointer(w, h, w, h, pos.x - r.left, pos.y - r.top, false);
        if (!point) return;
        UINT lines = 3;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        // Keep a line the same size when a large navigation title collapses.
        float delta = -float(GET_WHEEL_DELTA_WPARAM(buttons)) / WHEEL_DELTA * std::min(lines, 40u) / 40;
        WheelBatch batch{};
        if (!pointers.wheel(*point, delta, &batch)) return;
        if (point->y * image.height < list.top || point->y * image.height >= list.bottom) return;
        // The guest owns the final position. Reuse the bounded list texture
        // until UIKit can lay out and submit the newly visible cells.
        if (wheelMotion && (point->x != wheelMotion->point.x || point->y != wheelMotion->point.y))
            return endPreview();
        // Apply the coalesced displacement once, before clipping. Otherwise
        // opposite partial detents near a boundary accumulate rounding drift.
        double base = wheelMotion ? (batch.sequence == wheelMotion->batch.sequence
                                     ? wheelMotion->base : wheelMotion->target) : shift;
        double target = wheelTarget(image, base, batch.delta);
        if (target == base && !wheelMotion) return;
        if (!SetTimer(window, 2, 1200, nullptr)) return endPreview();
        stopWheelClock();
        wheelMotion = WheelMotion{shift, target, base, batch, *point, std::chrono::steady_clock::now()};
        BOOL animate = TRUE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0);
        if (animate && std::abs(target - shift) >= 3) {
            if (!wheelTimer) wheelTimer = CreateWaitableTimerExW(nullptr, nullptr,
                CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_MODIFY_STATE | SYNCHRONIZE);
            advanceWheel();
        } else setShift(int(std::lround(target)));
    }

    void pointer(UINT message, WPARAM flags, LPARAM location) {
        if (finished || closing || image.bgra.empty()) return;
        auto r = viewport();
        POINT origin{};
        if (!ClientToScreen(window, &origin)) return cancelContact();
        OffsetRect(&r, origin.x, origin.y);
        if (auto change = windowPointer(pointers, r, message, flags, location, GetPointerInfoHistory)) {
            highSurrogate = 0;
            if (change->phase == IUWP_POINTER_CANCEL) endPreview();
            else preview(change->phase, change->point);
        }
    }

    void mouse(UINT message, WPARAM buttons, LPARAM location) {
        if (finished || image.bgra.empty()) return;
        bool press = message == WM_LBUTTONDOWN;
        auto active = pointers.contact();
        if (active && *active != 1) return;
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
        bool accepted = pointers.push(phase, 1, *p);
        if (accepted) preview(phase, *p);
        if (!accepted || phase == IUWP_POINTER_UP) ReleaseCapture();
    }

    bool composing = false;
    bool shortcut(WPARAM vk, LPARAM flags) {
        if (finished || image.bgra.empty() || GetFocus() != window) return false;
        auto down = [](int key) { return (GetKeyState(key) & 0x8000) != 0; };
        auto key = clipboard::shortcutKey(vk, down(VK_CONTROL), down(VK_MENU), down(VK_SHIFT), localPasteboard);
        if (!key) return false;
        if (key >= IUWP_KEY_LEFT) {
            if (!usesUIKit || composing || down(VK_LWIN) || down(VK_RWIN)) return false;
            highSurrogate = 0;
            if (key == IUWP_KEY_FORWARD_DELETE && (flags & (1u << 30))) return true;
            return pointers.pushKey(key);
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
            if (!now || !sequence) return {};
            if (now != sequence && GetClipboardOwner() != hwnd) return {};
            return now;
        };
        ClipboardAction action;
        if (readsClipboard(key)) {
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
                if (w == 4) {
                    KillTimer(hwnd, 4);
                    SetWindowTextW(hwnd, self->title.c_str());
                }
                if (w == 2) self->endPreview();
                if (w == 3 && self->wheelFallback) self->advanceWheel();
                if (self->image.bgra.empty()) InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            case WM_PAINT: self->paint(); return 0;
            case WM_PRINTCLIENT:
                if (!(l & PRF_CHECKVISIBLE) || IsWindowVisible(hwnd))
                    self->printClient(reinterpret_cast<HDC>(w));
                return 0;
            case WM_IME_STARTCOMPOSITION:
                self->composing = true;
                self->placeIme();
                break;
            case WM_IME_ENDCOMPOSITION: self->composing = false; break;
            case WM_IME_NOTIFY:
                if (w == IMN_OPENCANDIDATE) self->placeIme();
                break;
            case WM_KEYDOWN:
                if (self->shortcut(w, l)) return 0;
                break;
            // Let the default IME window manage composition. WM_IME_CHAR
            // delivers committed UTF-16 to this Unicode window exactly once.
            case WM_CHAR: case WM_IME_CHAR: case WM_UNICHAR:
                if (message == WM_UNICHAR && w == UNICODE_NOCHAR) return TRUE;
                self->character(message, w, l);
                return 0;
            case WM_MOUSEWHEEL:
                self->wheel(w, l);
                return 0;
            // Consume the pointer stream consistently so DefWindowProc
            // does not promote the same touch into a second mouse gesture.
            case WM_POINTERENTER: case WM_POINTERLEAVE: return 0;
            case WM_POINTERDOWN: case WM_POINTERUPDATE: case WM_POINTERUP: case WM_POINTERCAPTURECHANGED:
                self->pointer(message, w, l);
                return 0;
            case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_MOUSEMOVE:
                self->mouse(message, w, l);
                return 0;
            case WM_CLOSE:
                if (!self->key.empty()) RemovePropW(hwnd, self->key.c_str());
                if (self->usesUIKit && !self->image.bgra.empty() && !self->finished) {
                    // The window goes away immediately. Give UIKit a bounded
                    // interval to deliver scene callbacks and finish saving.
                    self->closeDeadline = GetTickCount64() + SceneVisibility::closeTimeoutMs;
                    self->scene.close();
                }
                [[fallthrough]];
            case WM_KILLFOCUS:
                self->composing = false;
                ++self->focusSession;
                self->image.imeCaret.reset();
                self->resetImePlacement();
                [[fallthrough]];
            case WM_CANCELMODE:
                self->endPreview();
                self->cancelContact();
                break;
            case WM_CAPTURECHANGED:
                if (self->pointers.contact() == 1) self->cancelContact();
                break;
            case WM_SIZE:
                self->endPreview();
                self->cancelContact();
                self->scene.show(w != SIZE_MINIMIZED);
                self->placeIme();
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            case WM_DPICHANGED: {
                self->updateIcons(LOWORD(w));
                auto r = reinterpret_cast<RECT*>(l);
                SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                self->placeIme();
                return 0;
            }
            case WM_DESTROY:
                self->resetImePlacement();
                self->composition.hide(self->trace);
                if (self->documentDrop) self->documentDrop->revoke();
                if (!self->key.empty()) RemovePropW(hwnd, self->key.c_str());
                break;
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

    void updateIcons(UINT dpi) {
        if (iconPath.empty()) return;
        WIN32_FILE_ATTRIBUTE_DATA file{};
        if (!GetFileAttributesExW(iconPath.c_str(), GetFileExInfoStandard, &file) ||
            (file.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            file.nFileSizeHigh || !file.nFileSizeLow || file.nFileSizeLow > (1u << 20)) return;
        auto apply = [&](HICON& current, WPARAM kind, int metric) {
            int size = GetSystemMetricsForDpi(metric, dpi);
            auto icon = static_cast<HICON>(LoadImageW(nullptr, iconPath.c_str(), IMAGE_ICON,
                                                      size, size, LR_LOADFROMFILE));
            if (!icon) return;
            SendMessageW(window, WM_SETICON, kind, reinterpret_cast<LPARAM>(icon));
            if (current) DestroyIcon(current);
            current = icon;
        };
        apply(largeIcon, ICON_BIG, SM_CXICON);
        apply(smallIcon, ICON_SMALL, SM_CXSMICON);
    }

    void enableFileDrop(const std::filesystem::path& home) {
        documentDrop.emplace();
        std::unique_ptr<DocumentDropTarget, decltype([](DocumentDropTarget* target) { target->Release(); })>
            target(new DocumentDropTarget([this, home](const auto& files) {
                if (closing) return false;
                auto target = window;
                auto origin = GetForegroundWindow();
                auto generation = focusSession.load();
                auto current = [this, target, origin, generation] {
                    auto foreground = GetForegroundWindow();
                    return target && origin && !closing && !finished && focusSession == generation &&
                        (foreground == origin || foreground == target) &&
                        IsWindowVisible(target) && IsWindowEnabled(target) && !IsIconic(target);
                };
                auto imported = importDocuments(home, files, [this] { return closing.load(); },
                                                false, DocumentInbox::Documents);
                bool copied = !imported.empty();
                if (copied && usesUIKit && current())
                    pointers.pushDocumentDrop([current, paths = std::move(imported)]() mutable {
                        return current() ? std::exchange(paths, {}) : std::vector<std::string>{};
                    });
                if (window && !closing) {
                    auto caption = title + (copied ? L" — Files copied to Documents/Inbox" :
                                            L" — File drop failed");
                    SetWindowTextW(window, caption.c_str());
                    SetTimer(window, 4, 5000, nullptr);
                }
                return copied;
            }));
        auto result = documentDrop->attach(window, target.get());
        if (FAILED(result)) {
            documentDrop.reset();
            if (trace) std::fprintf(stderr, "desktop file drop unavailable: %#lx\n", static_cast<unsigned long>(result));
        }
    }

    void create(std::wstring_view appTitle, Display& display, const std::filesystem::path& documentHome) {
        title = appTitle;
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
        if (!CreateWindowExW(0, className, title.c_str(), style,
                work.left + (width - w) / 2, work.top + (height - h) / 2, w, h,
                nullptr, nullptr, instance, this)) winError("create desktop window");
        if (!key.empty() && !SetPropW(window, key.c_str(), reinterpret_cast<HANDLE>(1)))
            winError("register application window");
        updateIcons(GetDpiForWindow(window));
        if (!documentHome.empty()) enableFileDrop(documentHome);
        SetTimer(window, 1, 50, nullptr);
        ShowWindow(window, SW_SHOW);
        UpdateWindow(window);
    }

    void submit(Frame frame) {
        uint64_t pixels = uint64_t(frame.width) * frame.height;
        if (!pixels || !frame.layers || frame.layers > IUWP_MAX_LAYERS ||
            pixels > UINT32_MAX / 4 / frame.layers || frame.bgra.size() != pixels * 4 * frame.layers)
            throw std::runtime_error("invalid desktop frame");
        // The CPU path may flatten the window stack. Do not predict a
        // translation underneath opaque panels, keyboards or other overlays.
        if (frame.list.up || frame.list.down) {
            const auto& list = frame.list;
            if (list.top >= list.bottom || list.bottom > frame.height ||
                list.up > frame.height || list.down > frame.height)
                throw std::runtime_error("invalid list geometry");
            size_t rows = iuwp_edge_rows(list, frame.height, 1) + iuwp_edge_rows(list, frame.height, 0);
            if (!frame.edges.empty() && frame.edges.size() != rows * frame.width * 4)
                throw std::runtime_error("invalid list edge data");
            size_t first = size_t(frame.width) * list.top * 4;
            size_t last = size_t(frame.width) * list.bottom * 4;
            if (frame.bgra[first + 3] != 255) frame.list = {};
            // A list layer can be translucent. Resolve its premultiplied
            // colors once over the same gutter used by both renderers.
            for (size_t i = 0; i < frame.edges.size(); i += 4) {
                unsigned inverse = 255 - frame.edges[i + 3];
                if (!inverse) continue;
                for (unsigned c = 0; c < 3; ++c) {
                    unsigned v = frame.edges[i+c] + (frame.bgra[first+c] * inverse + 127) / 255;
                    frame.edges[i+c] = uint8_t(std::min(v, 255u));
                }
                frame.edges[i+3] = 255;
            }
            for (uint32_t layer = 1; frame.list.bottom && layer < frame.layers; ++layer) {
                auto data = frame.bgra.data() + pixels * 4 * layer;
                if (std::any_of(data + first, data + last, [](uint8_t b) { return b != 0; })) {
                    frame.list = {};
                    break;
                }
            }
        }
        {
            std::lock_guard lock(mutex);
            std::swap(pending, frame);
            pendingWheels = polledWheels;
            pendingDrag = polledDrag;
            pendingFocus = focusSession.load();
        }
        SetEvent(changed);
    }

    int run(Mounts paths, std::function<int(const Mounts&)> guest) {
        paths.present = [this](Frame frame) { submit(std::move(frame)); };
        paths.pollPointer = [this] {
            auto point = pointers.poll();
            if (point) polledDrag.consume(*point);
            return point;
        };
        paths.inputWaiting = [this](bool wheelOnly) {
            return wheelOnly ? pointers.wheelWaiting() : !pointers.empty();
        };
        paths.pollInput = [this] {
            auto input = pointers.pollInput();
            if (input && input->key == IUWP_KEY_WHEEL) ++polledWheels;
            if (input && !input->key) {
                polledDrag.consume(input->pointer);
                if (asyncList && input->pointer.phase == IUWP_POINTER_MOVE)
                    input->composedListFrame = composedPan.frameFor(polledDrag.press);
            }
            return input;
        };
        if (!paths.home.empty() && !paths.runtime.empty()) {
            paths.pickDocument = [this, home = paths.home]
                                 (std::optional<PickFilter> filter) -> std::vector<std::string> {
                if (!filter) return {};
                std::unique_lock lock(mutex);
                if (closing || request) return {};
                request = PickerRequest{std::string(filter->types), filter->multiple && !filter->photo};
                SetEvent(changed);
                picked.wait(lock, [this] { return closing || !request; });
                if (closing) return {};
                auto files = std::exchange(selected, {});
                lock.unlock();
                return stageDocuments(home, files, *filter, [this] { return closing.load(); });
            };
        }
        frameTiming = std::find(paths.environment.begin(), paths.environment.end(), "IUWP_FRAME_TIMING=1")
                      != paths.environment.end();
        asyncList = composition.enabled && std::find(paths.environment.begin(), paths.environment.end(),
            "IUWP_ASYNC_LIST=1") != paths.environment.end();
        usesUIKit = !paths.runtime.empty();
        localPasteboard = usesUIKit && (paths.localPasteboard || paths.isolatedPasteboard);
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
            HANDLE events[] = {changed, wheelTimer};
            DWORD count = wheelArmed ? 2 : 1;
            auto result = MsgWaitForMultipleObjectsEx(count, events, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (result == WAIT_FAILED) winError("wait for desktop events");
            if (closing) break; // A synchronous close may have destroyed the HWND during the wait.
            if (count == 2 && result == WAIT_OBJECT_0 + 1 && wheelArmed) {
                wheelArmed = false;
                advanceWheel();
                UpdateWindow(window);
            }
            if (result == WAIT_OBJECT_0) {
                // Read completion before taking the frame. A guest finishing
                // later will wake us again, even if its last frame was taken.
                bool done = finished.load();
                Frame next{};
                uint64_t wheels;
                uint64_t focus;
                DragSample drag;
                std::optional<PickerRequest> picker;
                {
                    std::lock_guard lock(mutex);
                    std::swap(next, pending);
                    wheels = pendingWheels;
                    focus = pendingFocus;
                    drag = pendingDrag;
                    picker = request;
                }
                if (!next.bgra.empty()) {
                    composedPan.reset();
                    if (image.bgra.empty()) KillTimer(window, 1);
                    // UIKit can send smaller animation frames. Pointer positions
                    // are normalized to the viewport, which only changes shape
                    // when the aspect ratio changes.
                    if (uint64_t(next.width) * image.height != uint64_t(next.height) * image.width)
                        cancelContact();
                    bool held = continueDrag(next, drag);
                    if (held || (wheelMotion && wheels != shownWheels)) next.recoverListRows(image);
                    if (!held && !keepWheelPreview(next, wheels)) endPreview();
                    shownWheels = wheels;
                    compositor.replace(image, next);
                    composition.replace(image, next);
                    image = std::move(next);
                    if (focusSession != focus || GetFocus() != window || GetForegroundWindow() != window)
                        image.imeCaret.reset();
                    if (image.imeCaret || imePlacement) placeIme();
                    if (held) preview(IUWP_POINTER_MOVE, latestPoint);
                    InvalidateRect(window, nullptr, FALSE);
                    UpdateWindow(window);
                }
                if (picker) {
                    std::vector<std::filesystem::path> choice;
                    if (!closing && GetForegroundWindow() == window) {
                        cancelContact();
                        choice = DocumentDialog{}.show(window, picker->types, picker->multiple);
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

bool activateDesktop(const wchar_t* home) {
    auto key = windowKey(home);
    HWND window = nullptr;
    while ((window = FindWindowExW(nullptr, window, Desktop::className, nullptr))) {
        if (!GetPropW(window, key.c_str())) continue;
        // Class names and window properties alone do not prove ownership.
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process) continue;
        wchar_t ours[32768], theirs[32768];
        DWORD count = 32768;
        bool queried = QueryFullProcessImageNameW(process, 0, theirs, &count);
        CloseHandle(process);
        std::error_code error;
        DWORD length = GetModuleFileNameW(nullptr, ours, 32768);
        if (!queried || !length || length >= 32768 ||
            !std::filesystem::equivalent(ours, theirs, error)) continue;
        if (IsIconic(window)) ShowWindowAsync(window, SW_RESTORE);
        auto popup = GetLastActivePopup(window);
        SetForegroundWindow(popup && IsWindowVisible(popup) ? popup : window);
        std::fputs("iUWP window reused\n", stderr);
        return true;
    }
    return false;
}

int runDesktop(std::wstring_view title, Mounts paths, std::function<int(const Mounts&)> runGuest,
               bool trace, DesktopLaunch launch) {
    Desktop desktop;
    if (launch != DesktopLaunch::direct) {
        desktop.key = windowKey(paths.home.c_str());
        // Serialize concurrent first opens and wait for a closing process
        // to finish writing preferences before another guest can start.
        HANDLE owner = CreateMutexW(nullptr, FALSE, (L"Local\\" + desktop.key).c_str());
        if (!owner) winError("create application window mutex");
        auto until = GetTickCount64() + SceneVisibility::closeTimeoutMs + 2000;
        for (;;) {
            DWORD result = WaitForSingleObject(owner, launch == DesktopLaunch::exclusive ? 0 : 50);
            if (result == WAIT_OBJECT_0 || result == WAIT_ABANDONED) {
                desktop.owner = owner;
                break;
            }
            if (result == WAIT_TIMEOUT && launch == DesktopLaunch::exclusive) {
                CloseHandle(owner);
                throw std::runtime_error("close the existing application window before starting a shared session");
            }
            if (result != WAIT_TIMEOUT || GetTickCount64() >= until) {
                CloseHandle(owner);
                throw std::runtime_error("application window is busy on another desktop or closing");
            }
            if (activateDesktop(paths.home.c_str())) {
                CloseHandle(owner);
                return 0;
            }
        }
    }
    if (launch != DesktopLaunch::direct) {
        setTaskbarIdentity(desktop.key, trace);
    } else if (!paths.home.empty() && !paths.bundleIdentifier.empty()) {
        // Do not opt a direct launch into the single-window protocol.
        try { setTaskbarIdentity(windowKey(paths.home.c_str()), trace); }
        catch (const std::system_error&) { /* Optional on filesystems without file IDs. */ }
    }
    // Only use the installer's re-encoded icon beside the versioned bundle.
    if (!paths.bundleIdentifier.empty() && paths.home.filename() == L"data" &&
        paths.bundle.parent_path() == paths.home.parent_path())
        desktop.iconPath = paths.home.parent_path() / L"shell.ico";
    desktop.trace = trace;
    desktop.composition.enabled = std::find(paths.environment.begin(), paths.environment.end(),
        "IUWP_DIRECT_COMPOSITION=1") != paths.environment.end();
    desktop.create(title, paths.display, paths.runtime.empty() ? std::filesystem::path{} : paths.home);
    return desktop.run(std::move(paths), std::move(runGuest));
}
} // namespace iuwp
