// SPDX-License-Identifier: GPL-3.0-or-later
// A real UIKit tree with an opaque scrolling subtree and a fixed sibling.
// In transaction mode only the initial scene and one content change rasterize.
#include "../../../tests/system/pattern.h"
#include "../../../third_party/ioswine/layer_scene.h"

extern long write(int, const void *, unsigned long);
extern int snprintf(char *, unsigned long, const char *, ...);
extern double CACurrentMediaTime(void);
extern void *CGColorSpaceCreateDeviceRGB(void);
extern void CGColorSpaceRelease(void *);
extern void *CGBitmapContextCreate(void *, unsigned long, unsigned long, unsigned long,
                                   unsigned long, void *, unsigned);
extern void CGContextScaleCTM(void *, double, double);
extern void CGContextTranslateCTM(void *, double, double);
extern void CGContextRelease(void *);

@interface UIView (Scene)
- (void)setFrame:(CGRect)frame;
- (void)setClipsToBounds:(_Bool)clips;
- (CGRect)frame;
- (void)layoutIfNeeded;
@end
@interface CALayer (Scene)
- (void)renderInContext:(void *)context;
- (CGRect)frame;
@end

enum { width = 390, height = 844, top = 76, viewport = 700, content = 1024, frames = 25 };
static unsigned pixels[width * content];
static unsigned renders;
static double renderSeconds;

static _Bool sendBytes(const void *bytes, unsigned length) {
    const unsigned char *p = bytes;
    while (length) {
        long n = write(1, p, length);
        if (n <= 0 || n > length) return 0;
        length -= n;
        p += n;
    }
    return 1;
}

static _Bool texture(CALayer *layer, unsigned rows, void *space) {
    void *ctx = CGBitmapContextCreate(pixels, width, rows, 8, width * 4, space, 2 | (2 << 12));
    if (!ctx) return 0;
    CGContextTranslateCTM(ctx, 0, rows);
    CGContextScaleCTM(ctx, 1, -1);
    double start = CACurrentMediaTime();
    [layer renderInContext:ctx];
    CGContextRelease(ctx);
    renderSeconds += CACurrentMediaTime() - start;
    ++renders;
    return sendBytes(pixels, width * rows * 4);
}

static IWLayerDraw draw(unsigned id, CGRect dst, CGRect clip) {
    return (IWLayerDraw){.kind = IW_SCENE_TEXTURE, .texture = id,
        .dst = {dst.x, dst.y, dst.width, dst.height},
        .clip = {clip.x, clip.y, clip.width, clip.height}, .uv = {0, 0, 1, 1}, .opacity = 1};
}

int main(int argc, char **argv) {
    @autoreleasepool {
        _Bool retained = argc == 2 && argv[1][0] == 'r';
        _Bool reference = argc == 2 && argv[1][0] == 'o';
        CGRect screen = {0, 0, width, height};
        CGRect clip = {0, top, width, viewport};
        CGRect bounds = {0, 0, width, content};
        UIView *window = [[UIView alloc] initWithFrame:screen];
        UIView *fixed = [[UIView alloc] initWithFrame:screen];
        UIView *scroll = [[UIView alloc] initWithFrame:clip];
        UIView *list = [[UIView alloc] initWithFrame:bounds];
        UIView *bars[barCount] = {0};
        pattern(fixed, screen, 0);
        pattern(list, bounds, bars);
        [scroll setClipsToBounds:1];
        [window addSubview:fixed];
        [window addSubview:scroll];
        [scroll addSubview:list];
        [window layoutIfNeeded];
        void *space = CGColorSpaceCreateDeviceRGB();
        if (!space || !bars[3]) return 1;
        double start = CACurrentMediaTime();
        for (unsigned i = 0; i < frames; ++i) {
            unsigned step = i <= 12 ? i : 24 - i;
            bounds.y = -24. * step;
            [list setFrame:bounds];
            if (i == 12) bars[3].backgroundColor = [UIColor colorWithRed:1 green:0 blue:0 alpha:1];
            [window layoutIfNeeded];
            if (!retained) {
                // Use the same pipe, GPU device and readback in both timed
                // paths. The independent oracle writes the guest bytes as-is.
                if (!reference) {
                    IWLayerScene scene = {width, height, 1, IW_SCENE_READBACK, i + 1};
                    IWLayerDraw root = draw(1, screen, screen);
                    uint32_t changed = 1;
                    if (!sendBytes(&scene, sizeof scene) || !sendBytes(&changed, sizeof changed) ||
                        !sendBytes(&root, sizeof root)) return 3;
                }
                if (!texture([window layer], height, space)) return 2;
                continue;
            }
            // Capture the model's actual clip and child geometry. Only the
            // producer knows when content changed. Never diff old pixels.
            CGRect viewportBox = [[scroll layer] frame];
            CGRect local = [[list layer] frame];
            local.x += viewportBox.x;
            local.y += viewportBox.y;
            IWLayerScene scene = {width, height, 2, IW_SCENE_READBACK, i + 1};
            IWLayerDraw draws[] = {draw(1, [[fixed layer] frame], screen), draw(2, local, viewportBox)};
            uint32_t changed = i == 0 ? 3 : i == 12 ? 2 : 0;
            if (!sendBytes(&scene, sizeof scene) || !sendBytes(&changed, sizeof changed) ||
                !sendBytes(draws, sizeof draws)) return 3;
            if ((changed & 1) && !texture([fixed layer], height, space)) return 4;
            if ((changed & 2) && !texture([list layer], content, space)) return 5;
        }
        char line[128];
        int n = snprintf(line, sizeof line, "LayerTrial renders=%u us=%llu raster_us=%llu\n", renders,
                         (unsigned long long)((CACurrentMediaTime() - start) * 1e6),
                         (unsigned long long)(renderSeconds * 1e6));
        if (n > 0 && n < sizeof line) write(2, line, n);
        CGColorSpaceRelease(space);
        [list release];
        [scroll release];
        [fixed release];
        [window release];
    }
    return 0;
}
