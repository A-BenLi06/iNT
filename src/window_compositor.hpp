// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "display.hpp"
#include <d2d1.h>
#include <bit>

namespace iuwp {
// Owned by the Win32 message thread. No guest pointers or graphics handles
// survive a paint. Only the factory and render target persist across frames.
class WindowCompositor {
    HMODULE dll = nullptr;
    ID2D1Factory* factory = nullptr;
    ID2D1DCRenderTarget* target = nullptr;
    bool unavailable = false;

    void discard() {
        if (target) target->Release();
        target = nullptr;
    }
    bool prepare(HDC dc, const RECT& client) {
        if (unavailable) return false;
        if (!factory) {
            unavailable = true;
            dll = LoadLibraryExW(L"d2d1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!dll) return false;
            using Create = HRESULT (WINAPI *)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**);
            auto create = std::bit_cast<Create>(GetProcAddress(dll, "D2D1CreateFactory"));
            if (!create || FAILED(create(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory),
                                        nullptr, reinterpret_cast<void**>(&factory)))) return false;
            unavailable = false;
        }
        if (!target) {
            auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_HARDWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
            HRESULT hr = factory->CreateDCRenderTarget(&props, &target);
            if (FAILED(hr)) {
                unavailable = hr != D2DERR_RECREATE_TARGET;
                return false;
            }
        }
        // PrintWindow can redirect WM_PAINT to a different DC. An HWND
        // swap chain would leave the redirected surface at the loading pose.
        return SUCCEEDED(target->BindDC(dc, &client));
    }
public:
    WindowCompositor() = default;
    WindowCompositor(const WindowCompositor&) = delete;
    WindowCompositor& operator=(const WindowCompositor&) = delete;
    ~WindowCompositor() {
        discard();
        if (factory) factory->Release();
        if (dll) FreeLibrary(dll);
    }

    bool paint(HWND window, HDC dc, RECT viewport, const Frame& frame) {
        RECT client{};
        if (frame.bgra.empty() || !GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0)
            return false;
        if (!prepare(dc, client)) {
            discard();
            return false;
        }
        auto dst = D2D1::RectF(float(viewport.left), float(viewport.top),
                              float(viewport.right), float(viewport.bottom));
        auto props = D2D1::BitmapProperties(D2D1::PixelFormat(
            DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        ID2D1Bitmap* textures[IUWP_MAX_LAYERS]{};
        uint32_t n = 0;
        for (; n < frame.layers; ++n) {
            const auto* pixels = frame.bgra.data() + size_t(n) * frame.width * frame.height * 4;
            if (FAILED(target->CreateBitmap(D2D1::SizeU(frame.width, frame.height), pixels,
                                            frame.width * 4, props, &textures[n]))) break;
        }
        bool ok = false;
        if (n == frame.layers) {
            target->BeginDraw();
            target->Clear(D2D1::ColorF(D2D1::ColorF::Black));
            for (uint32_t i = 0; i < n; ++i) target->DrawBitmap(textures[i], dst);
            ok = SUCCEEDED(target->EndDraw());
        }
        while (n) textures[--n]->Release();
        if (!ok) discard();
        return ok;
    }
};
}
