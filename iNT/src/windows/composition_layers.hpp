// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../runtime/display.hpp"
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
        TextureBands dirty{};
        TextureScroll copy{};
    };
    std::array<Layer, IUWP_MAX_LAYERS> layers;
    struct ScrollGeometry {
        int top = 0, bottom = 0, shift = 0, edgeSource = 0;
        bool operator==(const ScrollGeometry&) const = default;
    };
    struct ScrollVisuals {
        ComPtr<IDCompositionVisual> top, bottom, list, exposed;
        ComPtr<IDCompositionSurface> edges;
        ScrollGeometry geometry;
        uint32_t rows = 0;
        bool attached = false, dirty = true;
    } scroll;
    struct ListBounds {
        uint32_t top = 0, bottom = 0, above = 0, rows = 0;
        bool operator==(const ListBounds&) const = default;
    };
    struct RetainedList {
        ComPtr<IDCompositionVisual> header, footer, clip, content;
        ComPtr<IDCompositionTranslateTransform> translation;
        ComPtr<IDCompositionSurface> texture;
        ListBounds bounds;
        bool dirty = true;
        int shift = 0;
        LARGE_INTEGER start{};
        double seconds = 0, delta = 0;
    } list;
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
    bool committed = false;

    void release() {
        if (visible && SUCCEEDED(target->SetRoot(nullptr))) device->Commit();
        visible = false;
        scroll = {};
        list = {};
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

    bool upload(IDCompositionSurface* targetSurface, D2D1_RECT_U r, const uint8_t* pixels) {
        UINT columns = r.right - r.left, rows = r.bottom - r.top;
        RECT area{LONG(r.left), LONG(r.top), LONG(r.right), LONG(r.bottom)};
        POINT offset{};
        ComPtr<IDXGISurface> surface;
        if (FAILED(targetSurface->BeginDraw(&area, IID_PPV_ARGS(surface.GetAddressOf()), &offset))) return false;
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
        if (FAILED(targetSurface->EndDraw()) || !ok) return false;
        uploaded += size_t(rows) * columns * 4;
        return true;
    }

    void damageWhole(Layer& layer) {
        layer.copy = {};
        layer.dirty = {};
        layer.dirty[0] = {0, 0, width, height};
    }

    bool scrollTexture(IDCompositionSurface* surface, TextureScroll move) {
        const LONG first = LONG(move.source);
        const LONG last = first + LONG(move.last - move.first);
        const RECT source{0, first, LONG(width), last};
        const RECT affected{0, std::min(first, LONG(move.first)), LONG(width), std::max(last, LONG(move.last))};
        return SUCCEEDED(surface->Scroll(&source, &affected, 0, LONG(move.first) - first));
    }

    bool clip(IDCompositionVisual* visual, IDCompositionSurface* surface, int first, int last) {
        if (first == last) return SUCCEEDED(visual->SetContent(nullptr));
        return SUCCEEDED(visual->SetContent(surface)) &&
               SUCCEEDED(visual->SetClip(D2D_RECT_F{0, float(first), float(width), float(last)}));
    }

    static ListBounds listBounds(const Frame& frame, int shift) {
        const auto& area = frame.list;
        if (frame.listTexture.empty() || !frame.width || !frame.layers ||
            area.top >= area.bottom || area.bottom > frame.height) return {};
        const auto above = iuwp_edge_rows(area, frame.height, 1);
        const auto below = iuwp_edge_rows(area, frame.height, 0);
        const auto rows = above + (area.bottom - area.top) + below;
        if (shift > int(above) || shift < -int(below) ||
            frame.listTexture.size() != size_t(rows) * frame.width * 4) return {};
        return {area.top, area.bottom, above, rows};
    }

    // Resample fine drag steps on the compositor clock. Large steps and the
    // initial drag threshold still track the pointer immediately. Wheel
    // curves decelerate, with enough final velocity to avoid a rounded stall.
    bool animateList(int targetShift, unsigned ms, bool drag) {
        LARGE_INTEGER now{}, frequency{};
        if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&now)) return false;
        double from = list.shift;
        if (list.seconds > 0) {
            double elapsed = double(now.QuadPart - list.start.QuadPart) / frequency.QuadPart;
            double left = std::clamp(1. - elapsed / list.seconds, 0., 1.);
            // Preserve a fine drag's sampled turning point. Interpolating
            // back to the same subpixel before reaching it loses the turn.
            // Wheels and long movements must stay continuous on retarget.
            bool turn = drag && std::abs(list.delta) <= 3. && (targetShift - list.shift) * list.delta > 0.;
            if (!turn) from += list.delta * left * (.5 + .5 * left);
        }
        if (drag ? std::abs(from - targetShift) > 3. : std::abs(from - targetShift) < 3.) return false;
        const double span = ms / 1000.;
        const double delta = from - targetShift;
        const float end = float(int(list.bounds.top) - int(list.bounds.above) + targetShift);
        ComPtr<IDCompositionAnimation> curve;
        if (FAILED(device->CreateAnimation(curve.GetAddressOf())) ||
            FAILED(curve->SetAbsoluteBeginTime(now)) ||
            FAILED(curve->AddCubic(0, float(end + delta), float(-1.5 * delta / span),
                                   float(.5 * delta / (span * span)), 0)) ||
            FAILED(curve->End(span, end)) ||
            FAILED(list.translation->SetOffsetY(curve.Get()))) return false;
        list.start = now;
        list.seconds = span;
        list.delta = delta;
        return true;
    }

    bool setList(const Frame& frame, ListBounds area, int shift, unsigned& ms, bool drag, bool& changed) {
        if (!list.texture) {
            auto& base = layers[0];
            for (auto** visual : {list.header.GetAddressOf(), list.footer.GetAddressOf(),
                                  list.clip.GetAddressOf(), list.content.GetAddressOf()})
                if (FAILED(device->CreateVisual(visual))) return false;
            // Clip the parent in fixed window coordinates. The entire list,
            // including both offscreen bands, moves as a single child.
            if (FAILED(device->CreateSurface(width, area.rows, DXGI_FORMAT_B8G8R8A8_UNORM,
                       DXGI_ALPHA_MODE_PREMULTIPLIED, list.texture.GetAddressOf())) ||
                !clip(list.header.Get(), base.surface.Get(), 0, int(area.top)) ||
                !clip(list.footer.Get(), base.surface.Get(), int(area.bottom), int(height)) ||
                FAILED(list.clip->SetClip(D2D_RECT_F{0, float(area.top), float(width), float(area.bottom)})) ||
                FAILED(list.content->SetContent(list.texture.Get())) ||
                FAILED(device->CreateTranslateTransform(list.translation.GetAddressOf())) ||
                FAILED(list.content->SetTransform(list.translation.Get())) ||
                FAILED(list.clip->AddVisual(list.content.Get(), TRUE, nullptr)) ||
                FAILED(base.visual->SetContent(nullptr))) return false;
            for (auto* visual : {list.header.Get(), list.footer.Get(), list.clip.Get()})
                if (FAILED(base.visual->AddVisual(visual, TRUE, nullptr))) return false;
            list.bounds = area;
        }
        bool rebase = list.dirty || !visible;
        if (list.dirty) {
            if (!upload(list.texture.Get(), {0, 0, width, area.rows}, frame.listTexture.data())) return false;
            list.dirty = false;
        }
        if (!rebase && list.shift == shift) {
            ms = 0; // Leave an in-flight animation untouched.
            return true;
        }
        // Subpixel motion needs linear interpolation. At rest inherit the
        // same sampling policy as the stationary window and other layers.
        if (rebase || !list.shift || !shift) {
            auto mode = shift ? DCOMPOSITION_BITMAP_INTERPOLATION_MODE_LINEAR
                              : DCOMPOSITION_BITMAP_INTERPOLATION_MODE_INHERIT;
            if (FAILED(list.content->SetBitmapInterpolationMode(mode))) return false;
        }
        // Cover two refresh intervals at 60 Hz. Integer pointer coordinates
        // can produce alternating short and long intervals at uniform speed.
        if (drag && list.shift && shift) ms = 34;
        if (rebase || !ms || !animateList(shift, ms, drag)) {
            list.seconds = 0;
            ms = 0;
            if (FAILED(list.translation->SetOffsetY(float(int(area.top) - int(area.above) + shift)))) return false;
        }
        list.shift = shift;
        changed = true;
        return true;
    }

    bool setScroll(const Frame& frame, int shift, Frame::EdgeBand band, bool& changed) {
        auto& layer = layers[0];
        if (!scroll.top) {
            for (auto** visual : {scroll.top.GetAddressOf(), scroll.bottom.GetAddressOf(),
                                  scroll.list.GetAddressOf(), scroll.exposed.GetAddressOf()})
                if (FAILED(device->CreateVisual(visual))) return false;
        }
        bool newEdges = false;
        const uint32_t rows = uint32_t(frame.edges.size() / (size_t(width) * 4));
        if (rows != scroll.rows) {
            scroll.edges.Reset();
            if (FAILED(device->CreateSurface(width, rows, DXGI_FORMAT_B8G8R8A8_UNORM,
                       DXGI_ALPHA_MODE_PREMULTIPLIED, scroll.edges.GetAddressOf()))) return false;
            scroll.rows = rows;
            scroll.dirty = newEdges = true;
        }
        if (scroll.dirty) {
            if (!upload(scroll.edges.Get(), {0, 0, width, rows}, frame.edges.data())) return false;
            scroll.dirty = false;
            changed = true;
        }
        // The offsets transform the clips as well as their textures.
        // In source coordinates the visible band and the newly exposed
        // rows tile the list exactly. Static chrome stays on the original
        // surface, with no duplicate base pixels underneath the band.
        ScrollGeometry geometry{int(frame.list.top), int(frame.list.bottom), shift, band.source};
        if (newEdges || !scroll.attached || geometry != scroll.geometry) {
            int start = geometry.top + std::max(0, -shift);
            int end = geometry.bottom - std::max(0, shift);
            if (!clip(scroll.top.Get(), layer.surface.Get(), 0, geometry.top) ||
                !clip(scroll.bottom.Get(), layer.surface.Get(), geometry.bottom, int(height)) ||
                !clip(scroll.list.Get(), layer.surface.Get(), start, end) ||
                !clip(scroll.exposed.Get(), scroll.edges.Get(), band.source, band.source + band.rows) ||
                FAILED(scroll.list->SetOffsetY(float(shift))) ||
                FAILED(scroll.exposed->SetOffsetY(float(band.destination - band.source)))) return false;
            scroll.geometry = geometry;
            changed = true;
        }
        if (!scroll.attached) {
            if (FAILED(layer.visual->SetContent(nullptr))) return false;
            for (auto* visual : {scroll.top.Get(), scroll.bottom.Get(), scroll.list.Get(), scroll.exposed.Get()})
                if (FAILED(layer.visual->AddVisual(visual, TRUE, nullptr))) return false;
            scroll.attached = true;
        }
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
    bool listAttached() const { return enabled && visible && list.texture; }
    bool canAnimateList(const Frame& frame, int targetShift) const {
        return listAttached() && !list.dirty && list.bounds == listBounds(frame, targetShift);
    }
    size_t uploadBytes() const { return uploaded; }
    bool committedFrame() const { return committed; }
    void hide(bool trace) {
        if (!visible) return;
        if (FAILED(target->SetRoot(nullptr)) || FAILED(device->Commit())) fail("hide visual tree", trace);
        visible = false;
    }

    void replace(const Frame& previous, const Frame& next) {
        if (!device || width != next.width || height != next.height) return;
        // A differently sized frame may have been skipped while hidden.
        if (list.texture && !list.dirty && (previous.width != width || previous.height != height ||
            previous.listTexture != next.listTexture)) list.dirty = true;
        if (scroll.edges && previous.edges != next.edges) scroll.dirty = true;
        size_t bytes = size_t(width) * height * 4;
        for (uint32_t i = 0; i < std::min(count, next.layers); ++i) {
            auto& layer = layers[i];
            if (i >= previous.layers || previous.width != width || previous.height != height) {
                damageWhole(layer);
                continue;
            }
            if (next.retainedBaseStamp && next.retainedBaseStamp == previous.retainedStamp &&
                !(next.changedLayers & (1ull << i))) continue;
            if (layer.copy.last) {
                // The preceding frame never made it to the surface. A new
                // scroll cannot reuse it as a source.
                damageWhole(layer);
                continue;
            }
            auto first = layer.dirty[0];
            if (!first.left && !first.top && first.right == width && first.bottom == height) continue;
            const bool cleanBase = i == 0 && std::none_of(layer.dirty.begin(), layer.dirty.end(),
                                                          [](auto r) { return r.bottom != 0; });
            addTextureDamage(layer.dirty, previous.bgra.data() + i * bytes, next.bgra.data() + i * bytes,
                             width, height);
            if (cleanBase) {
                TextureBands damage{};
                layer.copy = planTextureScroll(previous, next, layer.dirty, damage, true);
                if (layer.copy.last) layer.dirty = damage;
            }
        }
    }

    bool paint(HWND window, const RECT& bounds, const Frame& frame, int shift, bool trace,
               unsigned animationMs = 0, bool drag = false) {
        uploaded = 0;
        committed = false;
        if (!enabled || frame.bgra.empty() || IsRectEmpty(&bounds)) return false;
        Frame::EdgeBand band{};
        const auto area = listBounds(frame, shift);
        if (shift && !area.rows) {
            band = frame.edgeBand(shift);
            const auto displacement = std::abs(int64_t(shift));
            // The established bitmap fallback also handles partially
            // recovered or missing edges with its gutter-color fill.
            if (band.rows != displacement || band.source < 0 ||
                frame.list.bottom <= frame.list.top ||
                displacement >= int64_t(frame.list.bottom - frame.list.top) ||
                size_t(band.source + band.rows) > frame.edges.size() / (size_t(frame.width) * 4))
                return false;
        }
        if (!prepare(window, trace)) return false;
        bool changed = !visible;
        if (width != frame.width || height != frame.height) {
            if (FAILED(root->RemoveAllVisuals())) return fail("reset visual size", trace);
            scroll = {};
            list = {};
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
            damageWhole(layer);
        }
        TextureScroll copied{};
        for (uint32_t i = 0; i < count; ++i) {
            auto& layer = layers[i];
            if (layer.copy.last) {
                if (scrollTexture(layer.surface.Get(), layer.copy)) {
                    copied = layer.copy;
                    layer.copy = {};
                    changed = true;
                } else {
                    damageWhole(layer);
                }
            }
            auto pixels = frame.bgra.data() + size_t(i) * width * height * 4;
            if (!uploadTextureDamage(layer.dirty, [&](D2D1_RECT_U rect) {
                changed = true;
                return upload(layer.surface.Get(), rect, pixels);
            })) return fail("upload layer", trace);
            layer.dirty = {};
        }
        if ((list.texture && area != list.bounds) || (scroll.attached && (area.rows || !shift))) {
            auto& base = layers[0];
            if (FAILED(base.visual->RemoveAllVisuals()) || FAILED(base.visual->SetContent(base.surface.Get())))
                return fail("restore list visual", trace);
            scroll.attached = false;
            list = {};
            changed = true;
        }
        const size_t beforeList = uploaded;
        if (area.rows) {
            if (!setList(frame, area, shift, animationMs, drag, changed)) return fail("update retained list", trace);
        } else if (shift && !setScroll(frame, shift, band, changed)) {
            return fail("update scroll visuals", trace);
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
        if (trace && changed && area.rows)
            std::fprintf(stderr, "desktop DirectComposition list frame=%u shift=%d rows=%u animation_ms=%u list_upload=%zu upload=%zu\n",
                         frame.retainedFrame, shift, area.rows, animationMs, uploaded - beforeList, uploaded);
        if (trace && copied.last)
            std::fprintf(stderr, "desktop DirectComposition retained scroll rows=%u shift=%d upload=%zu\n",
                         copied.last - copied.first, int(copied.first) - int(copied.source), uploaded);
        committed = changed;
        return true;
    }
};
} // namespace iuwp
