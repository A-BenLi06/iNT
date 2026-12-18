// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/document.hpp"
#include "../src/document_dialog.hpp"
#include <cstdio>

// A private desktop cannot have a foreground window. Exercise the actual
// dialog separately without changing the desktop host's foreground policy.
int wmain(int argc, wchar_t** argv) {
    if (argc != 5) return 1;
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
    auto selected = iuwp::DocumentDialog{}.show(owner, filter.types, filter.multiple);
    // Never open any other file, even if the dialog returned one unexpectedly.
    if (selected.size() != 1 || selected[0] != argv[2]) return 5;
    auto staged = iuwp::stageDocuments(argv[1], selected, filter);
    if (staged.size() != 1) return 6;
    std::puts(staged[0].c_str());
    auto cancelled = iuwp::DocumentDialog{}.show(owner, filter.types, filter.multiple);
    if (!cancelled.empty() || !iuwp::stageDocuments(argv[1], cancelled, filter).empty()) return 7;

    filter = {"txt", false, true};
    selected = iuwp::DocumentDialog{}.show(owner, filter.types, filter.multiple);
    if (selected.size() != 2 || selected[0] != argv[3] || selected[1] != argv[4]) return 8;
    staged = iuwp::stageDocuments(argv[1], selected, filter);
    if (staged.size() != 2) return 9;
    for (auto& path : staged) std::puts(path.c_str());
    // The shell should reject an excessive selection in its entirety.
    if (!iuwp::DocumentDialog{}.show(owner, filter.types, filter.multiple).empty()) return 10;
    cancelled = iuwp::DocumentDialog{}.show(owner, filter.types, filter.multiple);
    if (!cancelled.empty() || !iuwp::stageDocuments(argv[1], cancelled, filter).empty()) return 11;
    DestroyWindow(owner);
    return 0;
}
