// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "display.hpp"
#include <d2d1.h>
#include <array>
#include <bit>
#include <cstring>

namespace iuwp {
// Owned by the Win32 message thread. Textures never outlive their target.
// Compare actual host snapshots, not guest object addresses or damage hints.
class WindowCompositor {
    HMODULE dll = nullptr;
    ID2D1Factory* factory = nullptr;
    ID2D1DCRenderTarget* target = nullptr;
    bool unavailable = false;
    // Bound the number of uploads per texture, even for noisy guest frames.
    using Bands = std::array<D2D1_RECT_U, 8>;
    struct Layer {
        ID2D1Bitmap* bitmap = nullptr;
        Bands dirty{};
    } cache[IUWP_MAX_LAYERS];
    uint32_t count = 0;
    size_t uploaded = 0;
    ID2D1Bitmap* edges = nullptr;
    ID2D1Bitmap* spare = nullptr;
    struct Scroll {
        uint32_t first, last, source;
    };
    void clearEdges() {
        if (edges) edges->Release();
        edges = nullptr;
    }

    static void damage(Bands& bands, const uint8_t* base, const uint8_t* now,
                       uint32_t width, uint32_t height, Scroll scroll = {}) {
        size_t pitch = size_t(width) * 4;
        const uint32_t rows = (height + bands.size() - 1) / bands.size();
        // Merge skipped frames too (e.g. while minimized). Compare whole
        // rows first, then inspect only pixels outside the known bounds.
        for (uint32_t y = 0; y < height; ++y, now += pitch) {
            uint32_t from = y >= scroll.first && y < scroll.last ? scroll.source + (y - scroll.first) : y;
            const auto* old = base + from * pitch;
            if (!std::memcmp(old, now, pitch)) continue;
            auto& rect = bands[y / rows];
            if (!rect.bottom) rect = {width, y, 0, y + 1};
            if (y < rect.top) rect.top = y;
            if (y >= rect.bottom) rect.bottom = y + 1;
            for (uint32_t x = 0; x < rect.left; ++x) {
                if (std::memcmp(old + 4*x, now + 4*x, 4)) {
                    rect.left = x;
                    break;
                }
            }
            for (uint32_t x = width; x > rect.right; --x) {
                if (std::memcmp(old + 4*(x-1), now + 4*(x-1), 4)) {
                    rect.right = x;
                    break;
                }
            }
        }
    }

    static size_t bytes(D2D1_RECT_U r) {
        return size_t(r.right - r.left) * (r.bottom - r.top) * 4;
    }

    // Build a candidate from the previous texture. The guest's scroll
    // range is only a hint. Compare every pixel against the new snapshot,
    // including pinned headers, fractional movement and newly exposed rows.
    void reuseScroll(const Frame& previous, const Frame& next, Layer& layer) {
        auto a = previous.list, b = next.list;
        if (!(a.up || a.down) || !(b.up || b.down)) return;
        // A collapsing navigation bar changes the remaining travel. Use
        // distance from the top first, then the bottom if the top is capped.
        int dy = next.listShiftFrom(previous);
        if (!dy) return;
        int first = std::max(int(b.top), int(a.top) + dy);
        int last = std::min(int(b.bottom), int(a.bottom) + dy);
        if (first >= last) return;
        auto cost = [](const Bands& bands) {
            size_t total = 0;
            for (auto r : bands) total += bytes(r);
            return total;
        };
        auto original = cost(layer.dirty);
        if (original < 65536) return;
        Scroll scroll{uint32_t(first), uint32_t(last), uint32_t(first - dy)};
        Bands changed{};
        damage(changed, previous.bgra.data(), next.bgra.data(), next.width, next.height, scroll);
        if (cost(changed) > original / 2) return;

        // D2D cannot copy overlapping rectangles in place. Write the whole
        // candidate to a second bitmap before committing any cache changes.
        if (!spare) {
            auto props = D2D1::BitmapProperties(layer.bitmap->GetPixelFormat(), 96, 96);
            if (FAILED(target->CreateBitmap(layer.bitmap->GetPixelSize(), nullptr, 0, props, &spare)))
                return;
        }
        auto copy = [&](uint32_t dst, uint32_t src, uint32_t rows) {
            if (!rows) return true;
            D2D1_POINT_2U origin{0, dst};
            D2D1_RECT_U rect{0, src, next.width, src + rows};
            return SUCCEEDED(spare->CopyFromBitmap(&origin, layer.bitmap, &rect));
        };
        if (!copy(0, 0, scroll.first) ||
            !copy(scroll.first, scroll.source, scroll.last - scroll.first) ||
            !copy(scroll.last, scroll.last, next.height - scroll.last)) return;
        std::swap(layer.bitmap, spare);
        layer.dirty = changed;
    }

    bool upload(Layer& layer, const uint8_t* pixels, uint32_t width) {
        auto copy = [&](D2D1_RECT_U r) {
            auto start = pixels + (size_t(r.top) * width + r.left) * 4;
            if (FAILED(layer.bitmap->CopyFromMemory(&r, start, width * 4))) return false;
            uploaded += bytes(r);
            return true;
        };
        D2D1_RECT_U pending{};
        for (auto r : layer.dirty) {
            if (!r.bottom) continue;
            if (pending.bottom) {
                D2D1_RECT_U combined{std::min(pending.left, r.left), pending.top,
                                     std::max(pending.right, r.right), r.bottom};
                // Allow one page of extra traffic to avoid a tiny D2D call.
                // Dense scrolling and full redraws stay a single upload.
                if (bytes(combined) <= bytes(pending) + bytes(r) + 4096) {
                    pending = combined;
                    continue;
                }
                if (!copy(pending)) return false;
            }
            pending = r;
        }
        if (pending.bottom && !copy(pending)) return false;
        layer.dirty = {};
        return true;
    }

    void trim(uint32_t keep) {
        if (!keep && spare) {
            spare->Release();
            spare = nullptr;
        }
        while (count > keep) {
            auto& item = cache[--count];
            item.bitmap->Release();
            item = {};
        }
    }

    void discard() {
        clearEdges();
        trim(0);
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

    void replace(const Frame& previous, const Frame& next) {
        clearEdges();
        if (previous.width != next.width || previous.height != next.height) return trim(0);
        trim(next.layers);
        size_t bytes = size_t(next.width) * next.height * 4;
        for (uint32_t i = 0; i < count; ++i) {
            auto& layer = cache[i];
            // Skip the diff only when every skipped texture is based on
            // the snapshot the window actually received.
            if (next.retainedBaseStamp && next.retainedBaseStamp == previous.retainedStamp &&
                !(next.changedLayers & (1ull << i))) continue;
            // Unpainted changes mean the texture no longer matches previous.
            bool clean = i == 0 && std::none_of(layer.dirty.begin(), layer.dirty.end(),
                                               [](auto r) { return r.bottom != 0; });
            damage(layer.dirty, previous.bgra.data() + i * bytes,
                   next.bgra.data() + i * bytes, next.width, next.height);
            if (clean) reuseScroll(previous, next, layer);
        }
    }
    void flatten(Frame& frame) {
        if (frame.layers > 1) {
            trim(0);
            frame.flatten();
        }
    }
    size_t uploadBytes() const { return uploaded; }

    bool paint(HWND window, HDC dc, RECT viewport, const Frame& frame, int shift) {
        uploaded = 0;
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
        for (uint32_t n = 0; n < frame.layers; ++n) {
            const auto* pixels = frame.bgra.data() + size_t(n) * frame.width * frame.height * 4;
            auto& layer = cache[n];
            if (!layer.bitmap) {
                if (FAILED(target->CreateBitmap(D2D1::SizeU(frame.width, frame.height), pixels,
                                                frame.width * 4, props, &layer.bitmap))) {
                    discard();
                    return false;
                }
                ++count;
                uploaded += size_t(frame.width) * frame.height * 4;
            } else if (!upload(layer, pixels, frame.width)) {
                discard();
                return false;
            }
        }
        // Upload the extra texture only when a drag actually exposes it.
        if (shift && !edges && !frame.edges.empty()) {
            auto rows = uint32_t(frame.edges.size() / (size_t(frame.width) * 4));
            if (FAILED(target->CreateBitmap(D2D1::SizeU(frame.width, rows), frame.edges.data(),
                                            frame.width * 4, props, &edges))) {
                discard();
                return false;
            }
            uploaded += frame.edges.size();
        }
        target->BeginDraw();
        target->Clear(D2D1::ColorF(D2D1::ColorF::Black));
        target->DrawBitmap(cache[0].bitmap, dst);
        if (shift) {
            // Restrict the translated source to the list. Use the leading
            // gutter color while waiting for newly exposed rows from UIKit.
            float scale = (dst.bottom - dst.top) / frame.height;
            float top = float(frame.list.top), bottom = float(frame.list.bottom);
            auto band = D2D1::RectF(dst.left, dst.top + top * scale, dst.right, dst.top + bottom * scale);
            auto gutter = D2D1::RectF(0, top, 1, top + 1);
            target->DrawBitmap(cache[0].bitmap, band, 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, gutter);
            if (edges) {
                auto edge = frame.edgeBand(shift);
                if (edge.rows) {
                    float y = float(edge.destination), from = float(edge.source);
                    auto src = D2D1::RectF(0, from, float(frame.width), from + edge.rows);
                    auto out = D2D1::RectF(dst.left, dst.top + y * scale, dst.right, dst.top + (y + edge.rows) * scale);
                    target->DrawBitmap(edges, out, 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, src);
                }
            }
            float first = top + std::max(0, -shift), last = bottom - std::max(0, shift);
            auto src = D2D1::RectF(0, first, float(frame.width), last);
            band.top = dst.top + (first + shift) * scale;
            band.bottom = dst.top + (last + shift) * scale;
            target->DrawBitmap(cache[0].bitmap, band, 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, src);
        }
        for (uint32_t i = 1; i < count; ++i) target->DrawBitmap(cache[i].bitmap, dst);
        bool ok = SUCCEEDED(target->EndDraw());
        if (!ok) discard();
        return ok;
    }
};
}
