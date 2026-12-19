// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from ioswine libsystem_kernel/src/{snapshot,ca_layer_capture}.c
// (MIT, Copyright (c) 2026 ioswine contributors, third_party/ioswine/LICENSE).
// The bitmap renderer has no render server for live backdrop filters.
#include "present.h"
extern Class objc_getClass(const char *);
extern id objc_getAssociatedObject(id, const void *);
extern void objc_setAssociatedObject(id, const void *, id, unsigned long);
extern Class object_getClass(id);
extern void *class_getInstanceMethod(Class, SEL);
extern double CACurrentMediaTime(void);
extern int iuwp_paint_windows(void *(*sample)(void *), void (*paint)(void *, void *),
                              _Bool *motion, _Bool deferFirst, _Bool preview, _Bool yieldToWheel);
typedef struct { double x, y, width, height; } Rect;

__attribute__((objc_root_class))
@interface NSObject
- (_Bool)isKindOfClass:(Class)cls;
- (instancetype)retain;
- (instancetype)autorelease;
@end
@interface NSNumber : NSObject
+ (instancetype)numberWithDouble:(double)value;
- (double)doubleValue;
@end
@interface NSArray : NSObject
- (unsigned long)count;
- (id)objectAtIndex:(unsigned long)index;
@end
@interface CATransaction : NSObject
+ (void)flush;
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
- (void)layoutIfNeeded;
- (NSArray *)subviews;
- (UITraitCollection *)traitCollection;
- (CALayer *)layer;
- (_Bool)isHidden;
- (double)alpha;
@end
typedef struct { double width, height; } Size;
typedef struct { double x, y; } Point;
typedef struct { double top, left, bottom, right; } Insets;
@interface UIView (ListGeometry)
- (Rect)bounds;
- (Rect)convertRect:(Rect)rect toView:(UIView *)view;
- (_Bool)isUserInteractionEnabled;
- (UIView *)superview;
- (UIView *)hitTest:(Point)point withEvent:(id)event;
@end
@interface UIScrollView : UIView
- (Size)contentSize;
- (void)setContentOffset:(Point)offset animated:(_Bool)animated;
- (Insets)adjustedContentInset;
- (_Bool)isScrollEnabled;
- (_Bool)isPagingEnabled;
- (_Bool)isDecelerating;
- (_Bool)isDragging;
@end
@interface UITabBarAppearance : NSObject
- (id)backgroundEffect;
- (id)backgroundImage;
- (id)backgroundColor;
@end
@interface UITabBar : UIView
- (UITabBarAppearance *)standardAppearance;
- (UITabBarAppearance *)scrollEdgeAppearance;
- (_Bool)isTranslucent;
- (id)backgroundImage;
- (id)barTintColor;
@end
@interface UIViewController : NSObject
- (UIViewController *)presentedViewController;
- (UIView *)viewIfLoaded;
@end
@interface UITabBarController : UIViewController
- (UITabBar *)tabBar;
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

// The classic tab bar uses a full-width effect under the buttons.
// On iOS 27.3 its public effect property can be nil even when the bar's
// standard appearance requests blur. At the scroll edge UIKit fades the
// effect out. Leave custom appearances and the button effects untouched.
static UIView *tabBackdrop(UIWindow *window) {
    UITabBarController *controller = (UITabBarController *)[window rootViewController];
    if (![controller isKindOfClass:objc_getClass("UITabBarController")] || ![controller viewIfLoaded]) return 0;
    UITabBar *bar = [controller tabBar];
    if ([bar isHidden] || ![bar isTranslucent] || [bar backgroundImage] || [bar barTintColor] ||
        [bar scrollEdgeAppearance] || [[bar layer] backgroundColor]) return 0;
    UITabBarAppearance *style = [bar standardAppearance];
    if ([style backgroundColor] || [style backgroundImage] ||
        ![[style backgroundEffect] isKindOfClass:objc_getClass("UIBlurEffect")]) return 0;
    NSArray *parts = [bar subviews];
    for (unsigned long i = 0; i < [parts count]; ++i) {
        UIView *background = [parts objectAtIndex:i];
        if (![background isKindOfClass:objc_getClass("_UIBarBackground")] ||
            [background isHidden] || [[background layer] backgroundColor]) continue;
        Rect box = [[background layer] bounds];
        NSArray *children = [background subviews];
        for (unsigned long j = 0; j < [children count]; ++j) {
            UIView *effect = [children objectAtIndex:j];
            if (![effect isKindOfClass:objc_getClass("UIVisualEffectView")] ||
                [effect isHidden] || [effect alpha] <= 0 || [[effect layer] backgroundColor]) continue;
            Rect area = [[effect layer] bounds];
            if (area.width == box.width && area.height == box.height) return effect;
        }
    }
    return 0;
}

static void *materialColor(_Bool dark) {
    return [[objc_getClass("UIColor") colorWithWhite:dark ? .11 : .95 alpha:1] CGColor];
}

static void drawMaterials(CALayer *root, UIAlertController *alert, UIView *tab, void *context) {
    Materials m = {.backdrop = objc_getClass("_UIDimmingKnockoutBackdropView"), .remaining = 512};
    UIView *view = [alert viewIfLoaded];
    if (m.backdrop) collect(view, &m, 0);
    if (!m.count && !tab) {
        [root renderInContext:context];
        return;
    }
    // The CPU renderer paints the action sheet's vibrant header white,
    // including in light mode. Normal alerts inherit their appearance.
    void *color = m.count ? materialColor([alert preferredStyle] == 0 ||
                                         [[view traitCollection] userInterfaceStyle] == 2) : 0;
    Class tx = objc_getClass("CATransaction");
    [tx begin];
    [tx setDisableActions:1];
    if (tab) [[tab layer] setBackgroundColor:materialColor([[tab traitCollection] userInterfaceStyle] == 2)];
    for (unsigned i = 0; i < m.count; ++i) [m.layers[i] setBackgroundColor:color];
    [root renderInContext:context];
    for (unsigned i = 0; i < m.count; ++i) [m.layers[i] setBackgroundColor:0];
    if (tab) [[tab layer] setBackgroundColor:0];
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

// Follow visible, full-width containers only. Stop at the first scroll
// container rather than descending into reusable cells or nested scrollers.
static UIScrollView *findList(UIView *view, UIWindow *window, Rect screen, unsigned depth, unsigned *left) {
    if (!view || !*left || depth >= 24) return 0;
    --*left;
    if ([view isHidden] || [view alpha] != 1 || ![view isUserInteractionEnabled]) return 0;
    Rect bounds = [view bounds];
    if (bounds.width != screen.width || bounds.height != screen.height) return 0;
    Rect box = [view convertRect:bounds toView:window];
    if (box.x != 0 || box.y != 0 || box.width != screen.width || box.height != screen.height) return 0;
    if ([view isKindOfClass:objc_getClass("UIScrollView")]) {
        if ([view isKindOfClass:objc_getClass("UICollectionView")] ||
            [view isKindOfClass:objc_getClass("UITableView")]) return (UIScrollView *)view;
        return 0;
    }
    NSArray *children = [view subviews];
    for (unsigned long i = [children count]; i && *left; --i) {
        UIScrollView *list = findList([children objectAtIndex:i-1], window, screen, depth+1, left);
        if (list) return list;
    }
    return 0;
}

static UIScrollView *activeList(UIWindow *window) {
    if ([[window rootViewController] presentedViewController]) return 0;
    unsigned left = 64;
    UIScrollView *list = findList(window, window, [window bounds], 0, &left);
    if (!list || ![list isScrollEnabled] || [list isPagingEnabled] ||
        [list isDecelerating]) return 0;
    return list;
}

extern _Bool iuwp_has_list_texture(uint32_t frame, void *layer);

_Bool iuwp_composed_pan(void *win, uint32_t frame) {
    UIScrollView *list = activeList(win);
    return list && [list isDragging] && iuwp_has_list_texture(frame, [list layer]);
}

static char topKey;

_Bool iuwp_wheel(void *win, const IuwpInput *event, _Bool refill) {
    UIWindow *window = win;
    if (!event->wheel || [[window rootViewController] presentedViewController]) return 0;
    // The preview needs a full-screen opaque list. Actual scrolling only
    // requires the nearest live scroll ancestor under the cursor.
    Rect screen = [window bounds];
    Point cursor = {screen.x + event->pointer.x * screen.width, screen.y + event->pointer.y * screen.height};
    UIView *hit = [window hitTest:cursor withEvent:0];
    Class scroll = objc_getClass("UIScrollView");
    for (unsigned i = 0; hit && i < 64 && ![hit isKindOfClass:scroll]; ++i)
        hit = [hit superview];
    if (![hit isKindOfClass:scroll]) return 0;
    UIScrollView *list = (UIScrollView *)hit;
    if (![list isScrollEnabled] || [list isPagingEnabled] || [list isDecelerating] || [list isDragging])
        return 0;
    Insets inset = [list adjustedContentInset];
    Rect bounds = [list bounds];
    Size size = [list contentSize];
    double minY = -inset.top, maxY = size.height + inset.bottom - bounds.height;
    if (size.width != bounds.width) return 0;
    // Collapsing a large navigation title can reduce the adjusted top
    // inset enough that a short list no longer has any scroll range.
    // Remember the expanded position on this list only, until we return.
    NSNumber *expanded = objc_getAssociatedObject(list, &topKey);
    if (event->wheel < 0 && expanded && [expanded doubleValue] < minY) {
        minY = [expanded doubleValue];
        if (maxY < bounds.y) maxY = bounds.y;
    }
    if (!(minY < maxY && bounds.y >= minY && bounds.y <= maxY)) return 0;
    double page = bounds.height - inset.top - inset.bottom;
    if (!(page > 0)) return 0;
    double dy = event->wheel * screen.height;
    double y = bounds.y + (dy < -page ? -page : dy > page ? page : dy);
    y = y < minY ? minY : y > maxY ? maxY : y;
    if (y == bounds.y) return 0;
    if (event->wheel > 0 && bounds.y == minY && !expanded)
        objc_setAssociatedObject(list, &topKey, [objc_getClass("NSNumber") numberWithDouble:minY], 1);
    _Bool returning = event->wheel < 0 && y == minY && expanded;
    if (returning) objc_setAssociatedObject(list, &topKey, 0, 0);
    // A rapid reversal may reach the remembered top before UIKit has
    // committed the first change to the title's adjusted inset.
    _Bool earlyReturn = refill && returning && y == -inset.top;
    _Bool expanding = y < -inset.top || earlyReturn;
    if (expanding) [[list retain] autorelease];
    [list setContentOffset:(Point){bounds.x, y} animated:0];
    if (expanding) {
        // UIKit may shift the offset again while restoring the title.
        // Correct only overscroll, after the new safe area is known.
        [objc_getClass("CATransaction") flush];
        [window layoutIfNeeded];
        Rect current = [list bounds];
        double top = -[list adjustedContentInset].top;
        // If layout pinned the list to a newly collapsed title, replay
        // the requested top once with that inset, then clamp overscroll.
        if (earlyReturn && current.y == top && top > y && ![list isDragging] && ![list isDecelerating]) {
            [list setContentOffset:(Point){current.x, y} animated:0];
            [objc_getClass("CATransaction") flush];
            [window layoutIfNeeded];
            current = [list bounds];
            top = -[list adjustedContentInset].top;
        }
        if (current.y < top && ![list isDragging] && ![list isDecelerating])
            [list setContentOffset:(Point){current.x, top} animated:0];
    }
    return 1;
}

IuwpList iuwp_list_bounds(void *win, double scale, unsigned height, void **layer) {
    UIScrollView *list = activeList(win);
    if (!list) return (IuwpList){0};
    Insets inset = [list adjustedContentInset];
    Rect bounds = [list bounds];
    Size size = [list contentSize];
    double top = inset.top * scale, bottom = height - inset.bottom * scale;
    double up = (size.height + inset.bottom - bounds.height - bounds.y) * scale;
    double down = (bounds.y + inset.top) * scale;
    // A held pan may have stretched past an endpoint. Only preview
    // movement back into the list, never amplify the overscroll.
    if ((up < 0 || down < 0) && [list isDragging]) {
        if (up < 0) up = 0;
        if (down < 0) down = 0;
    }
    // A collapsed title may be the only remaining upward scroll. Keep
    // preview geometry in sync with the wheel path for the return trip.
    if (down == 0) {
        NSNumber *expanded = objc_getAssociatedObject(list, &topKey);
        // A drag can collapse the title without passing through iuwp_wheel.
        // Remember the resting top only when there is real upward travel.
        if (up > 0 && !expanded && ![list isDragging])
            objc_setAssociatedObject(list, &topKey, [objc_getClass("NSNumber") numberWithDouble:bounds.y], 1);
        if (expanded && [expanded doubleValue] < bounds.y) {
            down = (bounds.y - [expanded doubleValue]) * scale;
            if (up < 0) up = 0;
        }
    }
    if (!(size.width == bounds.width && top >= 0 && bottom <= height &&
          bottom - top >= height * .5 && up >= 0 && down >= 0 && up + down >= 1))
        return (IuwpList){0};
    *layer = [list layer];
    return (IuwpList){(unsigned)(top + .5), (unsigned)bottom,
                      up < height ? (unsigned)up : height, down < height ? (unsigned)down : height};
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
    UIView *tab = tabBackdrop(window);
    if (alert || tab) drawMaterials(root, alert, tab, context);
    else [root renderInContext:context];
}

int iuwp_compose_windows(_Bool *animating, _Bool preview, _Bool yieldToWheel) {
    // A synchronous redraw very near the starting pose can consume most
    // of a short dismissal. Leave the previous frame up for one timer turn
    // and keep the main loop free to process input during that interval.
    static double firstSampleAt;
    if (animating && firstSampleAt && CACurrentMediaTime() < firstSampleAt) return 1;
    _Bool first = animating && !firstSampleAt;
    int status = iuwp_paint_windows(sampleWindow, drawWindow, animating, first, preview, yieldToWheel);
    if (!animating || !*animating) firstSampleAt = 0;
    else if (first) firstSampleAt = CACurrentMediaTime() + .025;
    return status;
}
