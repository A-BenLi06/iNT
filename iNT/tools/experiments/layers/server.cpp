// SPDX-License-Identifier: GPL-3.0-or-later
// Retain GPU textures across guest transactions. Synchronous readback here
// is solely for comparing each result with a separate CoreAnimation render.
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d2d1.h>
#include <wrl/client.h>
#include <fcntl.h>
#include <io.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>
#include "../../../third_party/ioswine/layer_scene.h"

using Microsoft::WRL::ComPtr;

static void check(HRESULT status) {
    if (FAILED(status)) throw status;
}
static void require(bool ok) {
    if (!ok) throw HRESULT(E_INVALIDARG);
}

static D2D1_RECT_F rectangle(const float* r) {
    for (unsigned i = 0; i < 4; ++i)
        require(r[i] >= -4096 && r[i] <= 4096 && r[i] == std::trunc(r[i]));
    require(r[2] > 0 && r[3] > 0);
    return D2D1::RectF(r[0], r[1], r[0] + r[2], r[1] + r[3]);
}

struct Server {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID3D11Texture2D> target, staging;
    ComPtr<ID2D1RenderTarget> painter;
    std::array<ComPtr<ID2D1Bitmap>, 2> layers;
    const D2D1_PIXEL_FORMAT format = D2D1::PixelFormat(
        DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    unsigned width, height;
    unsigned geometryOnly = 0;
    size_t uploaded = 0;

    void open(unsigned w, unsigned h) {
        require(w && h && w <= 4096 && h <= 4096);
        width = w;
        height = h;
        check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
            device.GetAddressOf(), nullptr, context.GetAddressOf()));
        check(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf()));
        D3D11_TEXTURE2D_DESC desc{w, h, 1, 1, format.format, {1, 0}, D3D11_USAGE_DEFAULT,
                                  D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
        check(device->CreateTexture2D(&desc, nullptr, target.GetAddressOf()));
        ComPtr<IDXGISurface> surface;
        check(target.As(&surface));
        auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_HARDWARE, format, 96, 96);
        check(factory->CreateDxgiSurfaceRenderTarget(surface.Get(), &props, painter.GetAddressOf()));
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        check(device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf()));
    }

    void submit(FILE* input, const IWLayerScene& scene) {
        require(scene.width == width && scene.height == height && scene.output == IW_SCENE_READBACK &&
                scene.count && scene.count <= layers.size());
        uint32_t changed;
        IWLayerDraw draw[2];
        require(fread(&changed, sizeof changed, 1, input) == 1 && changed < (1u << scene.count) &&
                fread(draw, sizeof *draw, scene.count, input) == scene.count);
        if (scene.count == 1) layers[1].Reset();
        D2D1_RECT_F dst[2], clip[2];
        for (unsigned i = 0; i < scene.count; ++i) {
            auto& d = draw[i];
            require(d.texture == i + 1 && d.kind == IW_SCENE_TEXTURE &&
                    d.opacity >= 0 && d.opacity <= 1 && !d.corner && !d.sigma &&
                    d.uv[0] == 0 && d.uv[1] == 0 && d.uv[2] == 1 && d.uv[3] == 1);
            for (unsigned j = 0; j < 4; ++j) require(!d.rgba[j] && !d.mask[j]);
            dst[i] = rectangle(d.dst);
            clip[i] = rectangle(d.clip);
            unsigned w = unsigned(d.dst[2]), h = unsigned(d.dst[3]);
            auto& texture = layers[i];
            if (changed & (1u << i)) {
                std::vector<uint32_t> pixels(size_t(w) * h);
                require(fread(pixels.data(), 4, pixels.size(), input) == pixels.size());
                texture.Reset();
                auto props = D2D1::BitmapProperties(format, 96, 96);
                check(painter->CreateBitmap({w, h}, pixels.data(), 4 * w, &props, texture.GetAddressOf()));
                uploaded += pixels.size() * 4;
            } else {
                require(texture && texture->GetPixelSize().width == w && texture->GetPixelSize().height == h);
            }
        }
        geometryOnly += !changed;
        painter->BeginDraw();
        painter->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));
        for (unsigned i = 0; i < scene.count; ++i) {
            painter->PushAxisAlignedClip(clip[i], D2D1_ANTIALIAS_MODE_ALIASED);
            painter->DrawBitmap(layers[i].Get(), dst[i], draw[i].opacity, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            painter->PopAxisAlignedClip();
        }
        check(painter->EndDraw());
    }

    void readback(FILE* out) {
        context->CopyResource(staging.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        bool ok = true;
        for (unsigned y = 0; y < height && ok; ++y)
            ok = fwrite(static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch, 4, width, out) == width;
        context->Unmap(staging.Get(), 0);
        require(ok);
    }
};

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) return 2;
    FILE* in = !wcscmp(argv[1], L"-") ? stdin : _wfopen(argv[1], L"rb");
    if (!in) return 3;
    if (in == stdin && _setmode(_fileno(in), _O_BINARY) == -1) return 3;
    FILE* out = _wfopen(argv[2], L"wb");
    if (!out) return 4;
    try {
        Server server{};
        unsigned frames = 0;
        IWLayerScene header{};
        while (auto size = fread(&header, 1, sizeof header, in)) {
            require(size == sizeof header && frames < 256 && header.frame == frames + 1);
            if (!frames) server.open(header.width, header.height);
            server.submit(in, header);
            server.readback(out);
            ++frames;
        }
        require(frames && feof(in) && !ferror(in) && fclose(out) == 0);
        fclose(in);
        printf("frames=%u geometryOnly=%u upload=%zu\n", frames, server.geometryOnly, server.uploaded);
    } catch (HRESULT error) {
        fprintf(stderr, "Layer transaction failed: 0x%08lx\n", static_cast<unsigned long>(error));
        return 1;
    }
    return 0;
}
