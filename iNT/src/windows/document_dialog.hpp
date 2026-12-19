// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../guest/present.h"
#include <windows.h>
#include <shobjidl.h>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace iuwp {
// The shell dialog belongs to the owner window's STA. File I/O stays on
// the guest worker, after the user confirms a selection.
struct DocumentDialog {
    HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileOpenDialog* dialog = nullptr;
    IShellItemArray* results = nullptr;
    ~DocumentDialog() {
        if (results) results->Release();
        if (dialog) dialog->Release();
        if (SUCCEEDED(initialized)) CoUninitialize();
    }

    std::vector<std::filesystem::path> show(HWND owner, std::string_view types, bool multiple) {
        if (FAILED(initialized) || FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                                           IID_PPV_ARGS(&dialog)))) return {};
        FILEOPENDIALOGOPTIONS options{};
        if (FAILED(dialog->GetOptions(&options))) return {};
        options |= FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST |
                   FOS_NOCHANGEDIR | FOS_DONTADDTORECENT | FOS_NODEREFERENCELINKS;
        if (multiple) options |= FOS_ALLOWMULTISELECT;
        else options &= ~FOS_ALLOWMULTISELECT;
        if (FAILED(dialog->SetOptions(options))) return {};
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
        DWORD count = 0;
        if (FAILED(dialog->Show(owner)) || FAILED(dialog->GetResults(&results)) ||
            FAILED(results->GetCount(&count)) || !count || count > (multiple ? IUWP_DOCUMENT_COUNT : 1u))
            return {};
        std::vector<std::filesystem::path> paths;
        paths.reserve(count);
        for (DWORD i = 0; i < count; ++i) {
            struct Item {
                IShellItem* item = nullptr;
                PWSTR path = nullptr;
                ~Item() {
                    CoTaskMemFree(path);
                    if (item) item->Release();
                }
            } selected;
            if (FAILED(results->GetItemAt(i, &selected.item)) ||
                FAILED(selected.item->GetDisplayName(SIGDN_FILESYSPATH, &selected.path))) return {};
            paths.emplace_back(selected.path);
        }
        return paths;
    }
};
} // namespace iuwp
