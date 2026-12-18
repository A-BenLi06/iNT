// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "display.hpp"
#include "texture_damage.hpp"
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <array>
#include <bit>
#include <cstdio>

namespace iuwp {
// DirectComposition owns the texture for each visible guest window and
// blends the premultiplied surfaces in the same order as Frame::flatten.
class CompositionLayers {
    template<class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    struct Layer {
        ComPtr<IDCompositionVisual> visual;
        ComPtr<IDCompositionSurface> surface;
        std::array<D2D1_RECT_U, 1> dirty{};
    };
    std::array<Layer, IUWP_MAX_LAYERS> layers;
    uint32_t width = 0, height = 0, count = 0;
    RECT viewport{};
    HMODULE d3d = nullptr, dcomp = nullptr;
    ComPtr<ID3D11Device> gpu;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDCompositionDevice> device;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> root;
    bool visible = false, initialized = false, unavailable = false;
    uint64_t retryAfter = 0;
    size_t uploaded = 0;

    void release() {
        if (visible && SUCCEEDED(target->SetRoot(nullptr))) device->Commit();
        visible = false;
        for (uint32_t i = 0; i < count; ++i) layers[i] = {};
        count = width = height = 0;
        viewport = {};
        root.Reset();
        target.Reset();
        device.Reset();
        context.Reset();
        gpu.Reset();
    }

    bool fail(const char* operation, bool trace) {
        if (trace) std::fprintf(stderr, "desktop DirectComposition fallback at %s\n", operation);
        release();
        unavailable = !initialized;
        retryAfter = GetTickCount64() + 1000;
        return false;
    }

    bool prepare(HWND window, bool trace) {
        if (device) return true;
        if (unavailable || GetTickCount64() < retryAfter) return false;
        if (!d3d) d3d = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dcomp) dcomp = LoadLibraryExW(L"dcomp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!d3d || !dcomp) return fail("load system libraries", trace);
        auto createGpu = std::bit_cast<decltype(&D3D11CreateDevice)>(GetProcAddress(d3d, "D3D11CreateDevice"));
        auto createDevice = std::bit_cast<decltype(&DCompositionCreateDevice)>(
            GetProcAddress(dcomp, "DCompositionCreateDevice"));
        if (!createGpu || !createDevice) return fail("resolve system libraries", trace);
        if (FAILED(createGpu(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                             nullptr, 0, D3D11_SDK_VERSION, gpu.GetAddressOf(), nullptr, context.GetAddressOf())))
            return fail("create D3D11 hardware device", trace);
        ComPtr<IDXGIDevice> dxgi;
        if (FAILED(gpu.As(&dxgi)) || FAILED(createDevice(dxgi.Get(), IID_PPV_ARGS(device.GetAddressOf()))) ||
            FAILED(device->CreateTargetForHwnd(window, TRUE, target.GetAddressOf())) ||
            FAILED(device->CreateVisual(root.GetAddressOf()))) return fail("create window visual tree", trace);
        if (trace) {
            ComPtr<IDXGIAdapter> adapter;
            DXGI_ADAPTER_DESC desc{};
            if (SUCCEEDED(dxgi->GetAdapter(adapter.GetAddressOf())) && SUCCEEDED(adapter->GetDesc(&desc)))
                std::fprintf(stderr, "desktop DirectComposition adapter=%ls\n", desc.Description);
        }
        initialized = true;
        return true;
    }

    bool update(Layer& layer, const uint8_t* pixels) {
        auto r = layer.dirty[0];
        UINT columns = r.right - r.left, rows = r.bottom - r.top;
        RECT area{LONG(r.left), LONG(r.top), LONG(r.right), LONG(r.bottom)};
        POINT offset{};
        ComPtr<IDXGISurface> surface;
        if (FAILED(layer.surface->BeginDraw(&area, IID_PPV_ARGS(surface.GetAddressOf()), &offset))) return false;
        ComPtr<IDXGISurface2> surface2;
        ComPtr<ID3D11Texture2D> texture;
        UINT subresource = 0;
        DXGI_SURFACE_DESC desc{};
        bool ok = offset.x >= 0 && offset.y >= 0 && SUCCEEDED(surface->GetDesc(&desc)) &&
            uint64_t(offset.x) + columns <= desc.Width && uint64_t(offset.y) + rows <= desc.Height &&
            SUCCEEDED(surface.As(&surface2)) &&
            SUCCEEDED(surface2->GetResource(IID_PPV_ARGS(texture.GetAddressOf()), &subresource));
        if (ok) {
            const UINT x = UINT(offset.x), y = UINT(offset.y);
            D3D11_BOX region{x, y, 0, x + columns, y + rows, 1};
            context->UpdateSubresource(texture.Get(), subresource, &region,
                                       pixels + (size_t(r.top) * width + r.left) * 4, width * 4, 0);
        }
        texture.Reset();
        surface2.Reset();
        surface.Reset();
        if (FAILED(layer.surface->EndDraw()) || !ok) return false;
        uploaded += size_t(rows) * columns * 4;
        layer.dirty = {};
        return true;
    }

public:
    CompositionLayers() = default;
    CompositionLayers(const CompositionLayers&) = delete;
    ~CompositionLayers() {
        release();
        if (dcomp) FreeLibrary(dcomp);
        if (d3d) FreeLibrary(d3d);
    }

    bool enabled = false;
    size_t uploadBytes() const { return uploaded; }
    void hide(bool trace) {
        if (!visible) return;
        if (FAILED(target->SetRoot(nullptr)) || FAILED(device->Commit())) fail("hide visual tree", trace);
        visible = false;
    }

    void replace(const Frame& previous, const Frame& next) {
        if (!device || width != next.width || height != next.height) return;
        size_t bytes = size_t(width) * height * 4;
        for (uint32_t i = 0; i < std::min(count, next.layers); ++i) {
            auto& layer = layers[i];
            if (i >= previous.layers || previous.width != width || previous.height != height) {
                layer.dirty[0] = {0, 0, width, height};
                continue;
            }
            if (next.retainedBaseStamp && next.retainedBaseStamp == previous.retainedStamp &&
                !(next.changedLayers & (1ull << i))) continue;
            addTextureDamage(layer.dirty, previous.bgra.data() + i * bytes, next.bgra.data() + i * bytes,
                             width, height);
        }
    }

    bool paint(HWND window, const RECT& bounds, const Frame& frame, bool trace) {
        uploaded = 0;
        if (!enabled || frame.bgra.empty() || IsRectEmpty(&bounds) || !prepare(window, trace)) return false;
        bool changed = !visible;
        if (width != frame.width || height != frame.height) {
            if (FAILED(root->RemoveAllVisuals())) return fail("reset visual size", trace);
            for (uint32_t i = 0; i < count; ++i) layers[i] = {};
            width = frame.width;
            height = frame.height;
            viewport = {};
            count = 0;
        }
        while (count > frame.layers) {
            auto& layer = layers[count - 1];
            if (FAILED(root->RemoveVisual(layer.visual.Get()))) return fail("remove layer", trace);
            layer = {};
            --count;
            changed = true;
        }
        while (count < frame.layers) {
            auto* below = count ? layers[count - 1].visual.Get() : nullptr;
            auto& layer = layers[count++];
            if (FAILED(device->CreateVisual(layer.visual.GetAddressOf())) ||
                FAILED(device->CreateSurface(width, height, DXGI_FORMAT_B8G8R8A8_UNORM,
                           DXGI_ALPHA_MODE_PREMULTIPLIED, layer.surface.GetAddressOf())) ||
                FAILED(layer.visual->SetContent(layer.surface.Get())) ||
                FAILED(root->AddVisual(layer.visual.Get(), TRUE, below))) return fail("add layer", trace);
            layer.dirty[0] = {0, 0, width, height};
        }
        for (uint32_t i = 0; i < count; ++i) {
            auto& layer = layers[i];
            if (!layer.dirty[0].bottom) continue;
            if (!update(layer, frame.bgra.data() + size_t(i) * width * height * 4))
                return fail("upload layer", trace);
            changed = true;
        }
        if (!EqualRect(&bounds, &viewport)) {
            D2D_MATRIX_3X2_F transform{};
            transform._11 = float(bounds.right - bounds.left) / width;
            transform._22 = float(bounds.bottom - bounds.top) / height;
            transform._31 = float(bounds.left);
            transform._32 = float(bounds.top);
            if (FAILED(root->SetTransform(transform))) return fail("transform visual tree", trace);
            viewport = bounds;
            changed = true;
        }
        if (!visible && FAILED(target->SetRoot(root.Get()))) return fail("attach visual tree", trace);
        visible = true;
        if (changed && (FAILED(gpu->GetDeviceRemovedReason()) || FAILED(device->Commit())))
            return fail("commit visual tree", trace);
        return true;
    }
};
} // namespace iuwp
