// SPDX-License-Identifier: GPL-3.0-or-later
// X5: two uploads at setup, then a single DirectComposition animation commit.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <dcompanimation.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include <vector>
#include "../../../third_party/ioswine/layer_scene.h"

using Microsoft::WRL::ComPtr;
constexpr UINT width = 390, height = 844, rows = 1024;

static void check(HRESULT hr) {
    if (FAILED(hr)) throw hr;
}

// Only accept the first retained transaction from guest.m. Later frames,
// including the guest's mid-scroll content replacement, are never replayed.
struct FirstFrame {
    IWLayerScene scene{width, height, 2, IW_SCENE_READBACK, 1};
    uint32_t changed = 3;
    IWLayerDraw fixed{IW_SCENE_TEXTURE, 1, {0, 0, width, height}, {0, 0, width, height},
                      {}, {0, 0, 1, 1}, {}, 1, 0, 0};
    IWLayerDraw list{IW_SCENE_TEXTURE, 2, {0, 76, width, rows}, {0, 76, width, 700},
                     {}, {0, 0, 1, 1}, {}, 1, 0, 0};
};
static_assert(sizeof(FirstFrame) == 224);

struct Playback {
    ComPtr<ID3D11Device> gpu;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDCompositionDevice> device;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> root, viewport, list;
    ComPtr<IDCompositionAnimation> animation;

    void upload(IDCompositionVisual* visual, const uint32_t* bgra, UINT h) {
        ComPtr<IDCompositionSurface> layer;
        check(device->CreateSurface(width, h, DXGI_FORMAT_B8G8R8A8_UNORM,
                                    DXGI_ALPHA_MODE_PREMULTIPLIED, layer.GetAddressOf()));
        POINT offset{};
        {
            ComPtr<IDXGISurface> surface;
            check(layer->BeginDraw(nullptr, IID_PPV_ARGS(surface.GetAddressOf()), &offset));
            ComPtr<IDXGISurface2> backing;
            ComPtr<ID3D11Texture2D> texture;
            UINT subresource{};
            check(surface.As(&backing));
            check(backing->GetResource(IID_PPV_ARGS(texture.GetAddressOf()), &subresource));
            UINT x = UINT(offset.x), y = UINT(offset.y);
            D3D11_BOX region{x, y, 0, x + width, y + h, 1};
            context->UpdateSubresource(texture.Get(), subresource, &region, bgra, width * 4, 0);
        }
        check(layer->EndDraw());
        check(visual->SetContent(layer.Get()));
    }

    void setup(HWND window, const uint32_t* bgra) {
        check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
            gpu.GetAddressOf(), nullptr, context.GetAddressOf()));
        ComPtr<IDXGIDevice> dxgi;
        check(gpu.As(&dxgi));
        check(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(device.GetAddressOf())));
        check(device->CreateTargetForHwnd(window, TRUE, target.GetAddressOf()));
        check(device->CreateVisual(root.GetAddressOf()));
        check(device->CreateVisual(viewport.GetAddressOf()));
        check(device->CreateVisual(list.GetAddressOf()));
        upload(root.Get(), bgra, height);
        upload(list.Get(), bgra + width * height, rows);
        // Parent-space clip stays still while the child moves underneath.
        check(viewport->SetClip(D2D_RECT_F{0, 76, width, 776}));
        check(list->SetOffsetY(76.f));
        check(viewport->AddVisual(list.Get(), TRUE, nullptr));
        check(root->AddVisual(viewport.Get(), TRUE, nullptr));
        check(target->SetRoot(root.Get()));
        check(device->Commit());
        check(device->WaitForCommitCompletion());
    }

    void start() {
        if (animation) return;
        check(device->CreateAnimation(animation.GetAddressOf()));
        check(animation->AddCubic(0., 76.f, -288.f, 0, 0));
        check(animation->AddCubic(1., -212.f, 288.f, 0, 0));
        check(animation->End(2., 76.f));
        check(list->SetOffsetY(animation.Get()));
        LARGE_INTEGER hz{}, qpc{};
        QueryPerformanceFrequency(&hz);
        check(device->Commit());
        QueryPerformanceCounter(&qpc);
        std::printf("%lld\n", qpc.QuadPart / hz.QuadPart * 1000000 +
                               qpc.QuadPart % hz.QuadPart * 1000000 / hz.QuadPart);
        std::fflush(stdout);
    }
};

static LRESULT CALLBACK receive(HWND window, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_APP + 1) {
        auto playback = reinterpret_cast<Playback*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        try {
            if (playback) playback->start();
        } catch (HRESULT hr) {
            std::fprintf(stderr, "Animation failed 0x%08lx\n", ULONG(hr));
            PostQuitMessage(1);
        }
        return 0;
    }
    if (msg == WM_DESTROY) PostQuitMessage(0);
    return DefWindowProcW(window, msg, w, l);
}

int wmain(int argc, wchar_t** argv) try {
    if (argc != 2) return 2;
    FILE* input = _wfopen(argv[1], L"rb");
    if (!input) return 3;
    FirstFrame header, expected;
    std::vector<uint32_t> pixels(width * (height + rows));
    bool valid = fread(&header, sizeof header, 1, input) == 1 &&
                 std::memcmp(&header, &expected, sizeof header) == 0 &&
                 fread(pixels.data(), 4, pixels.size(), input) == pixels.size();
    fclose(input);
    if (!valid) return 4;
    if (!SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return 5;
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = receive;
    cls.lpszClassName = L"iUWP.Desktop";
    if (!RegisterClassW(&cls)) return 6;
    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    RECT rect{0, 0, width, height};
    if (!AdjustWindowRectExForDpi(&rect, style, FALSE, 0, GetDpiForSystem())) return 7;
    HWND window = CreateWindowExW(0, cls.lpszClassName, L"iNT layer animation",
        style, 16, 16, rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, cls.hInstance, nullptr);
    if (!window) return 7;
    RECT client{};
    if (!GetClientRect(window, &client) || !SetWindowPos(window, nullptr, 0, 0,
            rect.right - rect.left + width - client.right, rect.bottom - rect.top + height - client.bottom,
            SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER)) return 7;
    Playback playback;
    playback.setup(window, pixels.data());
    ShowWindow(window, SW_SHOWNOACTIVATE);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&playback));
    std::puts("ready");
    std::fflush(stdout);
    MSG msg{};
    while (int status = GetMessageW(&msg, nullptr, 0, 0)) {
        if (status < 0) return 8;
        DispatchMessageW(&msg);
    }
    return int(msg.wParam);
} catch (HRESULT hr) {
    std::fprintf(stderr, "Layer setup failed 0x%08lx\n", ULONG(hr));
    return 1;
}
