// SPDX-License-Identifier: GPL-3.0-or-later
#include "../src/windows/document.hpp"
#include "../src/windows/document_dialog.hpp"
#include "../src/windows/document_drop.hpp"
#include <shlobj.h>
#include <cstdio>

static int dropDocuments(HWND owner, const std::filesystem::path& home, wchar_t** paths) {
    iuwp::DocumentDropRegistration registration;
    std::vector<std::string> imported;
    auto target = new iuwp::DocumentDropTarget([&](const auto& files) {
        imported = iuwp::importDocuments(home, files, {}, false, iuwp::DocumentInbox::Documents);
        return !imported.empty();
    });
    struct DropRef {
        IDropTarget* value;
        ~DropRef() { value->Release(); }
    } ref{target};
    if (FAILED(registration.attach(owner, target))) return 12;

    struct Selection {
        PIDLIST_ABSOLUTE first = nullptr, second = nullptr, parent = nullptr;
        IDataObject* data = nullptr;
        ~Selection() {
            if (data) data->Release();
            CoTaskMemFree(parent);
            CoTaskMemFree(second);
            CoTaskMemFree(first);
        }
        bool create(const wchar_t* a, const wchar_t* b) {
            if (FAILED(SHParseDisplayName(a, nullptr, &first, 0, nullptr)) ||
                FAILED(SHParseDisplayName(b, nullptr, &second, 0, nullptr))) return false;
            parent = ILCloneFull(first);
            PCUITEMID_CHILD children[]{ILFindLastID(first), ILFindLastID(second)};
            return parent && ILRemoveLastID(parent) &&
                SUCCEEDED(SHCreateDataObject(parent, 2, children, nullptr, IID_PPV_ARGS(&data)));
        }
    } valid, invalid;
    auto folder = std::filesystem::path(paths[1]).parent_path() / L"directory";
    if (!std::filesystem::create_directory(folder) || !valid.create(paths[0], paths[1]) ||
        !invalid.create(paths[0], folder.c_str())) return 13;

    DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
    if (FAILED(target->DragEnter(valid.data, 0, {}, &effect)) || effect != DROPEFFECT_COPY) return 14;
    effect = DROPEFFECT_MOVE;
    if (FAILED(target->DragOver(0, {}, &effect)) || effect != DROPEFFECT_NONE ||
        FAILED(target->Drop(valid.data, 0, {}, &effect)) || !imported.empty()) return 15;
    effect = DROPEFFECT_COPY;
    if (FAILED(target->Drop(invalid.data, 0, {}, &effect)) || effect != DROPEFFECT_NONE ||
        !imported.empty() || std::filesystem::exists(home / "Documents")) return 16;
    effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
    if (FAILED(target->Drop(valid.data, 0, {}, &effect)) || effect != DROPEFFECT_COPY || imported.size() != 2)
        return 17;
    for (const auto& path : imported) std::puts(path.c_str());
    return 0;
}

// A private desktop cannot have a foreground window. Exercise the actual
// dialog separately without changing the desktop host's foreground policy.
int wmain(int argc, wchar_t** argv) {
    bool drop = argc == 5 && std::wstring_view(argv[1]) == L"--drop";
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
    if (drop) {
        auto result = dropDocuments(owner, argv[2], argv + 3);
        DestroyWindow(owner);
        return result;
    }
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
