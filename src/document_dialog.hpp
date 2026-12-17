// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <windows.h>
#include <shobjidl.h>
#include <filesystem>
#include <string>
#include <string_view>

namespace iuwp {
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
} // namespace iuwp
