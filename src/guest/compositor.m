// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from ioswine libsystem_kernel/src/{snapshot,ca_layer_capture}.c
// (MIT, Copyright (c) 2026 ioswine contributors, third_party/ioswine/LICENSE).
// The bitmap renderer has no render server for live backdrop filters.
extern Class objc_getClass(const char *);
extern Class object_getClass(id);
extern void *class_getInstanceMethod(Class, SEL);
extern double CACurrentMediaTime(void);
extern int iuwp_paint_windows(void *(*sample)(void *), void (*paint)(void *, void *),
                              _Bool *motion, _Bool deferFirst);
typedef struct { double x, y, width, height; } Rect;

__attribute__((objc_root_class))
@interface NSObject
- (_Bool)isKindOfClass:(Class)cls;
@end
@interface NSArray : NSObject
- (unsigned long)count;
- (id)objectAtIndex:(unsigned long)index;
@end
@interface CATransaction : NSObject
+ (void)begin;
+ (void)setDisableActions:(_Bool)disabled;
+ (void)commit;
@end
@interface CALayer : NSObject
- (Rect)bounds;
- (instancetype)initWithLayer:(id)layer;
- (CALayer *)presentationLayer;
- (NSArray *)animationKeys;
- (NSArray *)sublayers;
- (CALayer *)mask;
- (void *)backgroundColor;
- (void)setBackgroundColor:(void *)color;
- (void)renderInContext:(void *)context;
@end
@interface UIColor : NSObject
+ (instancetype)colorWithWhite:(double)white alpha:(double)alpha;
- (void *)CGColor;
@end
@interface UITraitCollection : NSObject
- (long)userInterfaceStyle;
@end
@interface UIView : NSObject
- (NSArray *)subviews;
- (UITraitCollection *)traitCollection;
- (CALayer *)layer;
@end
@interface UIViewController : NSObject
- (UIViewController *)presentedViewController;
- (UIView *)viewIfLoaded;
@end
@interface UIAlertController : UIViewController
- (long)preferredStyle;
@end
@interface UIWindow : UIView
- (UIViewController *)rootViewController;
@end

// Only visit model layers. Requesting a presentation tree can invoke
// initWithLayer: on descendants, including unsupported Swift copy initializers.
typedef struct {
    void *baseInitializer;
    Rect window;
    unsigned remaining;
    _Bool animated;
} Inspection;

static _Bool inspect(CALayer *layer, Inspection *tree, unsigned depth) {
    if (!layer) return 1;
    if (!tree->remaining || depth >= 48 ||
        class_getInstanceMethod(object_getClass(layer), @selector(initWithLayer:)) != tree->baseInitializer)
        return 0;
    --tree->remaining;
    // A caret or button highlight alone should not soften the whole screen.
    if (!tree->animated && [[layer animationKeys] count]) {
        Rect box = [layer bounds];
        tree->animated = box.width >= tree->window.width * .5 && box.height >= tree->window.height * .5;
    }
    if (!inspect([layer mask], tree, depth + 1)) return 0;
    NSArray *children = [layer sublayers];
    unsigned long count = [children count];
    for (unsigned long i = 0; i < count; ++i)
        if (!inspect([children objectAtIndex:i], tree, depth + 1)) return 0;
    return 1;
}

// On iOS 27.3 UIAlertController supplies a rounded knockout view, but
// renderInContext: omits the blur. Supply a neutral material inside that
// existing clip, leaving the real labels, separators and actions above it.
typedef struct {
    Class backdrop;
    CALayer *layers[32];
    unsigned count, remaining;
} Materials;

static void collect(UIView *view, Materials *m, unsigned depth) {
    if (!view || !m->remaining || depth >= 32 || m->count == 32) return;
    --m->remaining;
    if ([view isKindOfClass:m->backdrop]) {
        CALayer *layer = [view layer];
        if (layer && ![layer backgroundColor]) m->layers[m->count++] = layer;
        return;
    }
    NSArray *children = [view subviews];
    unsigned long count = [children count];
    for (unsigned long i = 0; i < count && m->remaining && m->count < 32; ++i)
        collect([children objectAtIndex:i], m, depth + 1);
}

static void drawDialog(CALayer *root, UIAlertController *alert, void *context) {
    Materials m = {.backdrop = objc_getClass("_UIDimmingKnockoutBackdropView"), .remaining = 512};
    UIView *view = [alert viewIfLoaded];
    if (m.backdrop) collect(view, &m, 0);
    if (!m.count) {
        [root renderInContext:context];
        return;
    }
    // The CPU renderer paints the action sheet's vibrant header white,
    // including in light mode. Normal alerts inherit their appearance.
    _Bool dark = [alert preferredStyle] == 0 || [[view traitCollection] userInterfaceStyle] == 2;
    void *color = [[objc_getClass("UIColor") colorWithWhite:dark ? .11 : .95 alpha:1] CGColor];
    Class tx = objc_getClass("CATransaction");
    [tx begin];
    [tx setDisableActions:1];
    for (unsigned i = 0; i < m.count; ++i) [m.layers[i] setBackgroundColor:color];
    [root renderInContext:context];
    for (unsigned i = 0; i < m.count; ++i) [m.layers[i] setBackgroundColor:0];
    [tx commit];
}

static UIAlertController *alertForWindow(void *window) {
    UIViewController *top = [(UIWindow *)window rootViewController];
    for (unsigned i = 0; i < 32; ++i) {
        UIViewController *next = [top presentedViewController];
        if (!next) break;
        top = next;
    }
    return [top isKindOfClass:objc_getClass("UIAlertController")] ? (UIAlertController *)top : 0;
}

static void *sampleWindow(void *window) {
    if (alertForWindow(window)) return 0;
    CALayer *root = [(UIWindow *)window layer];
    Inspection tree = {
        .baseInitializer = class_getInstanceMethod(objc_getClass("CALayer"), @selector(initWithLayer:)),
        .window = [root bounds], .remaining = 1024
    };
    if (!tree.baseInitializer || !inspect(root, &tree, 0) || !tree.animated) return 0;
    return [root presentationLayer];
}

static void drawWindow(void *window, void *context) {
    CALayer *root = [(UIWindow *)window layer];
    UIAlertController *alert = alertForWindow(window);
    if (alert) drawDialog(root, alert, context);
    else [root renderInContext:context];
}

int iuwp_compose_windows(_Bool *animating) {
    // A synchronous redraw very near the starting pose can consume most
    // of a short dismissal. Leave the previous frame up for one timer turn
    // and keep the main loop free to process input during that interval.
    static double firstSampleAt;
    if (animating && firstSampleAt && CACurrentMediaTime() < firstSampleAt) return 1;
    _Bool first = animating && !firstSampleAt;
    int status = iuwp_paint_windows(sampleWindow, drawWindow, animating, first);
    if (!animating || !*animating) firstSampleAt = 0;
    else if (first) firstSampleAt = CACurrentMediaTime() + .025;
    return status;
}
