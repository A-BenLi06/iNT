// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../guest/present.h"
#include <windows.h>
#include <ole2.h>
#include <shlobj.h>
#include <algorithm>
#include <filesystem>
#include <functional>
#include <utility>
#include <vector>

namespace iuwp {
class DocumentDropTarget final : public IDropTarget {
    using Files = std::vector<std::filesystem::path>;
    ULONG refs = 1;
    bool accepts = false;
    std::function<bool(const Files&)> receive;

    static Files read(IDataObject* data) {
        FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        struct Medium {
            STGMEDIUM value{};
            ~Medium() { if (value.tymed != TYMED_NULL) ReleaseStgMedium(&value); }
        } medium;
        if (!data || FAILED(data->GetData(&format, &medium.value)) || medium.value.tymed != TYMED_HGLOBAL)
            return {};
        HGLOBAL memory = medium.value.hGlobal;
        size_t bytes = GlobalSize(memory);
        constexpr size_t maxPath = 32767;
        if (bytes < sizeof(DROPFILES) || bytes > sizeof(DROPFILES) +
                (IUWP_DOCUMENT_COUNT * (maxPath + 1) + 1) * sizeof(wchar_t)) return {};
        auto drop = static_cast<const DROPFILES*>(GlobalLock(memory));
        if (!drop) return {};
        struct Unlock {
            HGLOBAL memory;
            ~Unlock() { GlobalUnlock(memory); }
        } unlock{memory};
        if (!drop->fWide || drop->pFiles < sizeof(DROPFILES) || drop->pFiles >= bytes ||
            drop->pFiles % alignof(wchar_t)) return {};
        auto next = reinterpret_cast<const wchar_t*>(reinterpret_cast<const char*>(drop) + drop->pFiles);
        auto end = next + (bytes - drop->pFiles) / sizeof(wchar_t);
        Files files;
        while (next < end && *next) {
            auto terminator = std::find(next, end, L'\0');
            if (terminator == end || size_t(terminator - next) > maxPath ||
                files.size() == IUWP_DOCUMENT_COUNT) return {};
            files.emplace_back(next, terminator);
            next = terminator + 1;
        }
        if (next == end) return {};
        return files;
    }

    static void effect(DWORD* allowed, bool copy) {
        *allowed &= copy ? DROPEFFECT_COPY : DROPEFFECT_NONE;
    }

public:
    explicit DocumentDropTarget(std::function<bool(const Files&)> callback) : receive(std::move(callback)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IDropTarget) return E_NOINTERFACE;
        *out = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto remaining = --refs;
        if (!remaining) delete this;
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL, DWORD* allowed) override {
        if (!allowed) return E_POINTER;
        FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        accepts = data && data->QueryGetData(&format) == S_OK;
        effect(allowed, accepts);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* allowed) override {
        if (!allowed) return E_POINTER;
        effect(allowed, accepts);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        accepts = false;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL, DWORD* allowed) noexcept override {
        if (!allowed) return E_POINTER;
        accepts = false;
        effect(allowed, true);
        if (!*allowed) return S_OK;
        try {
            auto files = read(data);
            effect(allowed, receive(files));
            return S_OK;
        } catch (...) {
            *allowed = DROPEFFECT_NONE;
            return E_FAIL;
        }
    }
};

class DocumentDropRegistration {
    HRESULT initialized = OleInitialize(nullptr);
    HWND registered = nullptr;

public:
    DocumentDropRegistration() = default;
    DocumentDropRegistration(const DocumentDropRegistration&) = delete;
    ~DocumentDropRegistration() {
        revoke();
        if (SUCCEEDED(initialized)) OleUninitialize();
    }
    HRESULT attach(HWND window, IDropTarget* target) {
        if (FAILED(initialized)) return initialized;
        auto result = RegisterDragDrop(window, target);
        if (SUCCEEDED(result)) registered = window;
        return result;
    }
    void revoke() {
        if (registered) RevokeDragDrop(std::exchange(registered, nullptr));
    }
};
} // namespace iuwp
