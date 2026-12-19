// MIT, Copyright (c) 2026 ioswine contributors. See LICENSE.
// CPU window collection and rendering adapted from libsystem_kernel/src/snapshot.c,
// revision 6abc931e37d9c687ef03eb7d73f2ecf081ef236a. Runs on the guest main thread.
#include "../../src/guest/present.h"
typedef unsigned long size_t;
typedef struct { double x, y; } CGPoint;
typedef struct { double width, height; } CGSize;
typedef struct { CGPoint origin; CGSize size; } CGRect;

extern int pthread_main_np(void);
extern void *calloc(size_t, size_t);
extern void free(void *);
extern char *getenv(const char *);
extern int memcmp(const void *, const void *, size_t);
extern Class objc_getClass(const char *);
extern void *CGColorSpaceCreateDeviceRGB(void);
extern void CGColorSpaceRelease(void *);
extern void *CGBitmapContextCreate(void *, size_t, size_t, size_t, size_t, void *, unsigned);
extern void CGContextSaveGState(void *);
extern void CGContextRestoreGState(void *);
extern void CGContextTranslateCTM(void *, double, double);
extern void CGContextScaleCTM(void *, double, double);
extern void CGContextRelease(void *);

// The buffer belongs to this module until the synchronous submit returns.
extern int iuwp_submit_frame(const void *bgra, unsigned width, unsigned height, unsigned stride);
extern int iuwp_submit_layers(const void *bgra, unsigned width, unsigned height, unsigned count);
extern int iuwp_submit_subtree(const void *bgra, IuwpList list, const void *texture,
                               const IuwpRetainedScene *scene);

__attribute__((objc_root_class))
@interface NSObject
- (_Bool)respondsToSelector:(SEL)selector;
@end
@interface NSArray : NSObject
+ (instancetype)arrayWithObject:(id)object;
- (NSArray *)arrayByAddingObject:(id)object;
- (_Bool)containsObject:(id)object;
- (unsigned long)count;
- (id)objectAtIndex:(unsigned long)index;
@end
@interface NSSet : NSObject
- (NSArray *)allObjects;
@end
@interface CATransaction : NSObject
+ (void)flush;
@end
@interface CALayer : NSObject
- (CGRect)bounds;
- (void)renderInContext:(void *)context;
@end
@interface UIScreen : NSObject
+ (instancetype)mainScreen;
- (CGRect)bounds;
- (double)scale;
@end
@interface UIView : NSObject
- (void)layoutIfNeeded;
- (CGRect)bounds;
- (CGRect)frame;
- (CALayer *)layer;
- (_Bool)isHidden;
- (double)alpha;
@end
@class UIWindowScene;
@interface UIWindow : UIView
- (UIWindowScene *)windowScene;
- (UIScreen *)screen;
- (double)windowLevel;
- (_Bool)isKeyWindow;
@end
@interface UIWindowScene : NSObject
- (UIScreen *)screen;
- (NSArray *)windows;
- (id)delegate;
@end
@interface NSObject (WindowProvider)
- (UIWindow *)window;
@end
@interface UIApplication : NSObject
+ (instancetype)sharedApplication;
- (NSSet *)connectedScenes;
- (NSArray *)windows;
@end

enum {
    maxWindows = 64,
    // Match the display service's limits before allocating a guest bitmap.
    maxDimension = 16384, maxFrameBytes = 64u << 20,
    kCGImageAlphaPremultipliedFirst = 2, kCGBitmapByteOrder32Little = 2 << 12
};
typedef struct { UIView *view; double level; } Entry;

// In local rendering mode UIKit can omit a custom UIWindow subclass from
// both window lists. Use its scene delegate's public window property as an
// additional source, while keeping the usual visibility and screen checks.
static NSArray *sceneWindows(UIWindowScene *scene) {
    if (![scene respondsToSelector:@selector(windows)]) return 0;
    NSArray *windows = [scene windows];
    id delegate = [scene delegate];
    if (![delegate respondsToSelector:@selector(window)]) return windows;
    UIWindow *window = [delegate window];
    if (![window respondsToSelector:@selector(windowScene)] ||
        [window windowScene] != scene || [windows containsObject:window]) return windows;
    return windows ? [windows arrayByAddingObject:window] :
                     [objc_getClass("NSArray") arrayWithObject:window];
}

static UIWindow *keyWindow(NSArray *windows) {
    unsigned long count = [windows count];
    for (unsigned long i = 0; i < count; ++i) {
        UIWindow *window = [windows objectAtIndex:i];
        if ([window isKeyWindow] && ![window isHidden] && [window alpha] > 0) return window;
    }
    return 0;
}

// Borrowed until the caller's autorelease pool is drained. The touch
// dispatcher retains the initial target for the lifetime of the gesture.
void *iuwp_key_window(void) {
    if (!pthread_main_np()) return 0;
    UIApplication *app = [UIApplication sharedApplication];
    NSArray *scenes = [[app connectedScenes] allObjects];
    unsigned long count = [scenes count];
    for (unsigned long i = 0; i < count; ++i) {
        UIWindow *window = keyWindow(sceneWindows([scenes objectAtIndex:i]));
        if (window) return window;
    }
    return keyWindow([app windows]);
}

// A scene can already have its own display while UIScreen.mainScreen still
// describes an unattached screen with zero bounds. Prefer the key window's
// scene, or the first scene with a visible window before a key is assigned.
static UIScreen *sceneScreen(NSArray *scenes) {
    UIScreen *first = 0;
    unsigned long total = [scenes count];
    for (unsigned long i = 0; i < total; ++i) {
        UIWindowScene *scene = [scenes objectAtIndex:i];
        if (![scene respondsToSelector:@selector(windows)] ||
            ![scene respondsToSelector:@selector(screen)]) continue;
        NSArray *windows = sceneWindows(scene);
        unsigned long n = [windows count];
        for (unsigned long j = 0; j < n; ++j) {
            UIWindow *win = [windows objectAtIndex:j];
            if ([win isHidden] || !([win alpha] > 0)) continue;
            if ([win isKeyWindow]) return [scene screen];
            if (!first) first = [scene screen];
        }
    }
    return first;
}

static unsigned collect(NSArray *windows, UIScreen *screen, Entry *entries, unsigned count) {
    unsigned long total = [windows count];
    for (unsigned long i = 0; i < total && count < maxWindows; ++i) {
        UIWindow *win = [windows objectAtIndex:i];
        UIWindowScene *scene = [win windowScene];
        UIScreen *attached = scene ? [scene screen] : [win screen];
        if (attached != screen || [win isHidden] || !([win alpha] > 0)) continue;
        CGRect bounds = [win bounds];
        if (!(bounds.size.width > 0 && bounds.size.height > 0)) continue;
        unsigned j = 0;
        while (j < count && entries[j].view != win) ++j;
        if (j < count) continue; // Both application and scene can list a window.
        double level = [win windowLevel];
        // Stable back-to-front order for windows sharing a level.
        while (j && entries[j - 1].level > level) {
            entries[j] = entries[j - 1];
            --j;
        }
        entries[j] = (Entry){win, level};
        ++count;
    }
    return count;
}

// The injected UIKit bridge can choose which layer tree to draw after
// layout. Direct snapshot callers keep the original model-layer path.
typedef void *(*SampleWindow)(void *window);
typedef void (*PaintWindow)(void *window, void *context);
// Optional observer installed by the injected bridge. Standalone snapshots
// do not need to link a clock, logger or any additional frameworks.
_Bool iuwp_capture_edges;
IuwpList (*iuwp_list_hint)(void *, double, unsigned, void **);
_Bool (*iuwp_ime_caret_hint)(void *, double[4]);
void (*iuwp_frame_marker)(const char *);
#define MARK(phase) do { if (iuwp_frame_marker) iuwp_frame_marker(phase); } while (0)
// Render a full-width slice of the list layer, independent of window chrome.
// The layer's bounds origin follows the scroll offset, unlike the window.
static _Bool paintRows(CALayer *layer, unsigned char *pixels, unsigned width, unsigned rows,
                       unsigned y, double scale, void *space) {
    if (!rows) return 1;
    void *ctx = CGBitmapContextCreate(pixels, width, rows, 8, width * 4, space,
        kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    if (!ctx) return 0;
    CGRect b = [layer bounds];
    CGContextTranslateCTM(ctx, 0, rows);
    CGContextScaleCTM(ctx, scale, -scale);
    CGContextTranslateCTM(ctx, -b.origin.x, -b.origin.y - y / scale);
    [layer renderInContext:ctx];
    CGContextRelease(ctx);
    return 1;
}

// Adapt ioswine ca_layer_scene.c's paint-order texture records. CoreGraphics
// still draws each visible window at full viewport size. Keeping the last
// successful snapshot lets an unchanged texture cross Mach as a reference.
static unsigned char *retainedPixels;
static uint32_t retainedWidth, retainedHeight, retainedCount, retainedFrame;
// Guest-only identity check. Do not retain a view hierarchy or send any
// Objective-C address to the compositor.
static uintptr_t retainedList;
_Bool iuwp_has_list_texture(uint32_t frame, void *layer) {
    return frame && frame == retainedFrame && retainedList && retainedList == (uintptr_t)layer;
}

static _Bool layerServer(void) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *value = getenv("IUWP_LAYER_SERVER");
        enabled = value && value[0] == '1' && !value[1];
    }
    return enabled != 0;
}

static _Bool retainWindows(void) {
    static int enabled = -1;
    if (enabled < 0) {
        const char *value = getenv("IUWP_RETAINED_WINDOWS");
        enabled = layerServer() || (value && value[0] == '1' && !value[1]);
    }
    return enabled != 0;
}

static _Bool submitRetained(unsigned char *pixels, uint32_t width, uint32_t height,
                            uint32_t count, IuwpList list, unsigned char *edges,
                            _Bool subtree, const IuwpImeCaret *caret) {
    IuwpRetainedScene scene = {0};
    _Bool sameShape = retainedWidth == width && retainedHeight == height && retainedCount == count;
    uint32_t next = retainedFrame + 1u;
    if (!next) next = 1;
    scene.scene = (IWLayerScene){width, height, count, IW_SCENE_READBACK, next};
    if (retainedPixels && sameShape && next != 1) scene.base = retainedFrame;
    const size_t bytes = (size_t)width * height * 4;
    for (uint32_t i = 0; i < count; ++i) {
        scene.draws[i] = (IWLayerDraw){
            .kind = IW_SCENE_TEXTURE, .texture = i + 1,
            .dst = {0, 0, width, height}, .clip = {0, 0, width, height},
            .uv = {0, 0, 1, 1}, .opacity = 1
        };
        if (!scene.base || memcmp(retainedPixels + i * bytes, pixels + i * bytes, bytes))
            scene.changed |= UINT64_C(1) << i;
    }
    int status = -1;
    if (subtree) {
        status = iuwp_submit_subtree(pixels, list, edges, &scene);
        if (!status) MARK("subtree-sent");
        else {
            MARK("subtree-fallback");
            // An older host expects the two edge bands packed together.
            // Drop the visible rows in place, keeping the same scene base
            // and the same allocation for both legacy retries.
            size_t stride = width * 4;
            size_t first = iuwp_edge_rows(list, height, 1) * stride;
            size_t end = first + iuwp_edge_rows(list, height, 0) * stride;
            size_t skip = (list.bottom - list.top) * stride;
            for (size_t i = first; i < end; ++i) edges[i] = edges[i + skip];
            if (caret) iuwp_stage_ime_caret(*caret);
        }
    }
    if (status) status = iuwp_submit_retained(pixels, list, edges, &scene);
    free(retainedPixels);
    retainedPixels = status ? 0 : pixels;
    retainedFrame = status ? 0 : next;
    retainedWidth = width;
    retainedHeight = height;
    retainedCount = count;
    return !status;
}

static _Bool imeCaret(Entry *entries, unsigned count, CGRect screen, IuwpImeCaret *out) {
    for (unsigned i = 0; i < count; ++i) {
        UIWindow *window = (UIWindow *)entries[i].view;
        if (![window isKeyWindow]) continue;
        double rect[4];
        if (!iuwp_ime_caret_hint(window, rect)) return 0;
        CGRect frame = [window frame], local = [window bounds];
        // Apply the same window and screen translations as the bitmap paint.
        double x = frame.origin.x - local.origin.x - screen.origin.x;
        double y = frame.origin.y - local.origin.y - screen.origin.y;
        *out = (IuwpImeCaret){(rect[0] + x) / screen.size.width, (rect[1] + y) / screen.size.height,
                              (rect[2] + x) / screen.size.width, (rect[3] + y) / screen.size.height};
        return 0 <= out->left && out->left < out->right && out->right <= 1 &&
               0 <= out->top && out->top < out->bottom && out->bottom <= 1;
    }
    return 0;
}

static int render(Entry *entries, unsigned count, UIScreen *screen, double scale,
                  SampleWindow sample, PaintWindow paint, _Bool *motion, _Bool deferFirst, _Bool preview, _Bool yieldToWheel) {
    if (!count || !(scale > 0)) return -1;
    MARK("layout");
    [objc_getClass("CATransaction") flush];
    for (unsigned i = 0; i < count; ++i) [entries[i].view layoutIfNeeded];
    MARK("sample");
    CGRect bounds = screen ? [screen bounds] : [entries[0].view bounds];
    double w = bounds.size.width * scale + 0.5, h = bounds.size.height * scale + 0.5;
    if (!(w >= 1 && w < maxDimension + 1 && h >= 1 && h < maxDimension + 1)) return -1;
    unsigned width = (unsigned)w, height = (unsigned)h, stride = width * 4;
    if (height > maxFrameBytes / stride) return -1;
    CALayer *poses[maxWindows] = {0};
    if (sample && motion) {
        *motion = 0;
        for (unsigned i = 0; i < count; ++i) {
            poses[i] = sample(entries[i].view);
            if (poses[i]) *motion = 1;
        }
        if (*motion && deferFirst) return 1; // Let the run loop advance before rasterizing.
        preview |= *motion;
    }
    // Layout and presentation sampling can outlast a wheel burst. Keep
    // UIKit's offset and let the next turn draw the newest position.
    if (yieldToWheel && iuwp_wheel_waiting() == 1) {
        MARK("skip-wheel");
        return IUWP_DEFER_WHEEL;
    }
    // Live drag previews and transitions can share the same reduced surface.
    if (preview && width >= 320 && height >= 320 && !((width | height) & 1)) {
        width /= 2;
        height /= 2;
        stride = width * 4;
        scale *= .5;
        MARK("reduced");
    }
    // ioswine ca_layer_capture.c rasterizes unsupported subtrees locally.
    // Take one such texture per window, in stable paint order. Fall back
    // to a single CoreGraphics context when the stack exceeds our budget.
    size_t bytes = (size_t)height * stride;
    _Bool split = screen && count > 1 && count <= maxFrameBytes / bytes;
retry:
    ;
    unsigned char *pixels = calloc(split ? count : 1, bytes);
    if (!pixels && split) { split = 0; goto retry; }
    if (!pixels) return -1;
    void *space = CGColorSpaceCreateDeviceRGB();
    if (!space) { free(pixels); return -1; }
    void *ctx = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (!ctx) {
            ctx = CGBitmapContextCreate(pixels + i * bytes, width, height, 8, stride, space,
                kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
            if (!ctx) break;
            // UIKit uses top-left points, the bitmap context bottom-left pixels.
            CGContextTranslateCTM(ctx, 0, height);
            CGContextScaleCTM(ctx, scale, -scale);
            CGContextTranslateCTM(ctx, -bounds.origin.x, -bounds.origin.y);
        }
        UIView *view = entries[i].view;
        CGContextSaveGState(ctx);
        if (screen) {
            CGRect frame = [view frame], local = [view bounds];
            CGContextTranslateCTM(ctx, frame.origin.x - local.origin.x, frame.origin.y - local.origin.y);
        }
        MARK("paint");
        if (poses[i]) [poses[i] renderInContext:ctx];
        else if (paint) paint(view, ctx);
        else [[view layer] renderInContext:ctx];
        CGContextRestoreGState(ctx);
        MARK("painted");
        if (split && i + 1 < count) {
            CGContextRelease(ctx);
            ctx = 0;
        }
    }
    int status = -1;
    if (ctx) {
        CGContextRelease(ctx);
        IuwpList list = {0};
        void *layer = 0;
        // A reduced live pan can still supply list geometry. Presentation
        // layer animations must never use the model's scroll bounds.
        if (screen && (!motion || !*motion) && iuwp_list_hint && (split || count == 1))
            list = iuwp_list_hint(entries[0].view, scale, height, &layer);
        unsigned above = iuwp_edge_rows(list, height, 1), below = iuwp_edge_rows(list, height, 0);
        size_t extra = (size_t)(above + below) * stride;
        unsigned char *edges = 0;
        _Bool retain = screen && width <= IW_SCENE_MAX_DIM && height <= IW_SCENE_MAX_DIM && retainWindows();
        _Bool subtree = 0;
        if (iuwp_capture_edges && layer && extra && extra <= maxFrameBytes - count * bytes) {
            // The displayable pixels are ready. Don't make a queued input
            // wait for two offscreen renders. Older hosts keep the old path.
            if (iuwp_input_waiting() == 1) {
                MARK("skip-edges");
            } else {
                MARK("edges");
                if (retain && !preview && layerServer() && list.top < list.bottom && list.bottom <= height) {
                    // One paint captures the list's visible content and both
                    // offscreen bands with a single model-layer bounds origin.
                    unsigned rows = above + (list.bottom - list.top) + below;
                    if (rows <= (maxFrameBytes - count * bytes) / stride) {
                        MARK("subtree");
                        edges = calloc(rows, stride);
                        subtree = edges && paintRows(layer, edges, width, rows, list.top - above, scale, space);
                        if (subtree) MARK("subtree-painted");
                        else {
                            MARK("subtree-fallback");
                            free(edges);
                        }
                    }
                }
                if (!subtree) {
                    edges = calloc(1, extra);
                    if (edges && (!paintRows(layer, edges, width, above, list.top - above, scale, space) ||
                                  !paintRows(layer, edges + above * stride, width, below, list.bottom, scale, space))) {
                        free(edges);
                        edges = 0;
                    }
                }
            }
        }
        MARK("submit");
        IuwpImeCaret caret;
        _Bool hasCaret = screen && !preview && iuwp_ime_caret_hint && imeCaret(entries, count, bounds, &caret);
        unsigned layers = split ? count : 1;
        retainedList = 0;
        // The next submission consumes the geometry even when rejected.
        if (retain) {
            if (hasCaret) iuwp_stage_ime_caret(caret);
            if (submitRetained(pixels, width, height, layers, list, edges, subtree, hasCaret ? &caret : 0)) {
                if (edges && !preview) retainedList = (uintptr_t)layer;
                status = 0;
                pixels = 0; // The retained snapshot now owns the allocation.
            }
        }
        if (edges && status) {
            if (hasCaret) iuwp_stage_ime_caret(caret);
            status = iuwp_submit_list_edges(pixels, width, height, count, list, edges);
        }
        free(edges);
        if (status && (list.up || list.down)) {
            if (hasCaret) iuwp_stage_ime_caret(caret);
            status = iuwp_submit_list(pixels, width, height, count, list);
        }
        if (status) {
            if (hasCaret) iuwp_stage_ime_caret(caret);
            status = split ? iuwp_submit_layers(pixels, width, height, count)
                           : iuwp_submit_frame(pixels, width, height, stride);
        }
    }
    CGColorSpaceRelease(space);
    free(pixels);
    if (split && status) { split = 0; goto retry; }
    return status;
}

int iuwp_present_view(void *view, double scale) {
    if (!view || !pthread_main_np()) return -1;
    @autoreleasepool {
        Entry entry = {(UIView *)view, 0};
        return render(&entry, 1, 0, scale, 0, 0, 0, 0, 0, 0);
    }
}

int iuwp_paint_windows(SampleWindow sample, PaintWindow paint, _Bool *motion, _Bool deferFirst, _Bool preview, _Bool yieldToWheel) {
    if (!pthread_main_np()) return -1;
    @autoreleasepool {
        UIApplication *app = [UIApplication sharedApplication];
        if (!app) return -1;
        NSArray *scenes = [[app connectedScenes] allObjects];
        UIScreen *screen = sceneScreen(scenes);
        if (!screen) screen = [UIScreen mainScreen]; // Legacy application windows.
        if (!screen) return -1;
        Entry entries[maxWindows];
        unsigned count = 0;
        unsigned long total = [scenes count];
        for (unsigned long i = 0; i < total && count < maxWindows; ++i) {
            UIWindowScene *scene = [scenes objectAtIndex:i];
            count = collect(sceneWindows(scene), screen, entries, count);
        }
        count = collect([app windows], screen, entries, count);
        return render(entries, count, screen, [screen scale], sample, paint, motion, deferFirst, preview, yieldToWheel);
    }
}

int iuwp_present_windows(void) {
    return iuwp_paint_windows(0, 0, 0, 0, 0, 0);
}
