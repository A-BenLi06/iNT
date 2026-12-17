// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/document.hpp"
#include "../src/document_dialog.hpp"
#include <cstdio>

// A private desktop cannot have a foreground window. Exercise the actual
// dialog separately without changing the desktop host's foreground policy.
int wmain(int argc, wchar_t** argv) {
    if (argc != 3) return 1;
    wchar_t name[64]{};
    if (!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME,
                                   name, sizeof name, nullptr) ||
        !std::wstring_view(name).starts_with(L"iUWP-") || GetForegroundWindow()) return 2;
    WNDCLASSW cls{};
    cls.lpszClassName = L"iUWP.Desktop";
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = DefWindowProcW;
    if (!RegisterClassW(&cls)) return 3;
    auto owner = CreateWindowExW(0, cls.lpszClassName, L"Picker test", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                 0, 0, 320, 480, nullptr, nullptr, cls.hInstance, nullptr);
    if (!owner) return 4;
    iuwp::PickFilter filter{IUWP_PHOTO_TYPES, true};
    auto selected = iuwp::DocumentDialog{}.show(owner, filter.types);
    // Never open any other file, even if the dialog returned one unexpectedly.
    if (selected != std::filesystem::path(argv[2])) return 5;
    auto staged = iuwp::stageDocument(argv[1], selected, filter);
    if (!staged) return 6;
    std::puts(staged->c_str());
    auto cancelled = iuwp::DocumentDialog{}.show(owner, filter.types);
    if (!cancelled.empty() || iuwp::stageDocument(argv[1], cancelled, filter)) return 7;
    DestroyWindow(owner);
    return 0;
}
