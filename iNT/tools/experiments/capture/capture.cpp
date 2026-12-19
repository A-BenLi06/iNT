// WGC visual-response probe for a known iUWP window. No pixels leave this process.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <chrono>
#include <cstdio>
#include <memory>
#include <vector>

using namespace winrt;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace winrt::Windows::Graphics::DirectX::Direct3D11;
using namespace std::chrono;

static bool matches(HWND window, DWORD expected) {
    DWORD pid{};
    wchar_t name[64]{};
    return GetWindowThreadProcessId(window, &pid) && pid == expected &&
        GetClassNameW(window, name, 64) && wcscmp(name, L"iUWP.Desktop") == 0;
}

int wmain(int argc, wchar_t** argv) try {
    if (argc != 4) return 2;
    auto number = [](const wchar_t* s) {
        wchar_t* end{};
        auto n = wcstoull(s, &end, 10);
        return *end || *s == L'-' ? 0ull : n;
    };
    HWND window = reinterpret_cast<HWND>(number(argv[1]));
    auto pid = number(argv[2]), duration = number(argv[3]);
    if (!pid || pid > MAXDWORD || !duration || duration > MAXDWORD) return 2;
    if (!matches(window, DWORD(pid))) return 3;
    init_apartment(apartment_type::multi_threaded);
    check_bool(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != nullptr);
    com_ptr<ID3D11Device> device;
    com_ptr<ID3D11DeviceContext> context;
    check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
    com_ptr<IInspectable> inspectable;
    check_hresult(CreateDirect3D11DeviceFromDXGIDevice(device.as<IDXGIDevice>().get(), inspectable.put()));
    GraphicsCaptureItem item{nullptr};
    auto factory = get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    check_hresult(factory->CreateForWindow(window, guid_of<GraphicsCaptureItem>(), put_abi(item)));
    const auto size = item.Size();

    RECT outer{}, client{};
    POINT origin{};
    check_hresult(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &outer, sizeof outer));
    check_bool(GetClientRect(window, &client));
    check_bool(ClientToScreen(window, &origin));
    // Center 75% of the width and 50% of the height, in physical client pixels.
    const LONG x = origin.x - outer.left + client.right / 8;
    const LONG y = origin.y - outer.top + client.bottom / 4;
    const LONG w = client.right * 3 / 4, h = client.bottom / 2;
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > size.Width || y + h > size.Height) return 5;
    const D3D11_BOX box{UINT(x), UINT(y), 0, UINT(x + w), UINT(y + h), 1};
    D3D11_TEXTURE2D_DESC desc{UINT(w), UINT(h), 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM,
        {1, 0}, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0};
    com_ptr<ID3D11Texture2D> staging;
    check_hresult(device->CreateTexture2D(&desc, nullptr, staging.put()));
    std::vector<uint32_t> previous(size_t(w) * h), initial;
    auto pool = Direct3D11CaptureFramePool::CreateFreeThreaded(inspectable.as<IDirect3DDevice>(),
        DirectXPixelFormat::B8G8R8A8UIntNormalized, 3, size);
    auto signal = std::make_shared<handle>(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    check_bool(bool(*signal));
    auto arrived = pool.FrameArrived(auto_revoke, [signal](auto&&, auto&&) { SetEvent(signal->get()); });
    auto session = pool.CreateCaptureSession(item);
    session.IsCursorCaptureEnabled(false);
    session.StartCapture();
    bool first = true;
    winrt::Windows::Graphics::SizeInt32 captured{};
    auto deadline = steady_clock::now() + seconds(4);
    while (steady_clock::now() < deadline) {
        if (!matches(window, DWORD(pid))) return 3;
        auto frame = pool.TryGetNextFrame();
        if (!frame) {
            check_bool(WaitForSingleObject(signal->get(), 20) != WAIT_FAILED);
            continue;
        }
        auto content = frame.ContentSize();
        // On a scaled desktop the initial item size can include a non-client
        // border that is absent in the delivered surface. Anchor to frame 1.
        if (first) captured = content;
        if (content.Width != captured.Width || content.Height != captured.Height ||
            x + w > content.Width || y + h > content.Height) return 5;
        // The WGC timestamp is relative to QPC, independent of CPU readback latency.
        auto us = duration_cast<microseconds>(frame.SystemRelativeTime()).count();
        auto surface = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        com_ptr<ID3D11Texture2D> texture;
        check_hresult(surface->GetInterface(__uuidof(ID3D11Texture2D), texture.put_void()));
        context->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, texture.get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE pixels{};
        check_hresult(context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &pixels));
        uint32_t difference = 0, fromInitial = 0;
        for (LONG row = 0; row < h; ++row) {
            auto src = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(pixels.pData) + row * pixels.RowPitch);
            auto dst = previous.data() + size_t(row) * w;
            for (LONG i = 0; i < w; ++i) {
                difference |= src[i] ^ dst[i];
                if (!first) fromInitial |= src[i] ^ initial[size_t(row) * w + i];
                dst[i] = src[i];
            }
        }
        context->Unmap(staging.get(), 0);
        if (first) {
            initial = previous;
            first = false;
            deadline = steady_clock::now() + milliseconds(duration);
            std::puts("ready");
        } else {
            std::printf("%lld %d %d\n", us, (difference & 0xffffff) != 0, (fromInitial & 0xffffff) == 0);
        }
        std::fflush(stdout);
    }
    return first ? 4 : 0;
} catch (const hresult_error& error) {
    std::fwprintf(stderr, L"WGC HRESULT=0x%08x %ls\n", uint32_t(error.code().value), error.message().c_str());
    return 1;
}
