// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from ioswine libsystem_kernel/src/cadisplay.c (MIT,
// Copyright (c) 2026 ioswine contributors, see third_party/ioswine/LICENSE).
// The local compositor has no display server to pulse CADisplayLink. Supply
// only UIScrollView's deceleration ticks. UIKit still chooses the destination,
// integrates the motion and calls the application's delegate.
#include "runloop.h"

extern Class objc_getClass(const char *);
extern void *class_getClassMethod(Class, SEL);
extern void *class_getInstanceMethod(Class, SEL);
extern void *method_setImplementation(void *, void *);
extern id objc_getAssociatedObject(id, const void *);
extern void objc_setAssociatedObject(id, const void *, id, unsigned long);
extern double CACurrentMediaTime(void);

__attribute__((objc_root_class))
@interface NSObject { Class isa; }
+ (instancetype)new;
- (instancetype)retain;
- (void)release;
- (void)dealloc;
- (_Bool)isKindOfClass:(Class)cls;
@end
@interface NSRunLoop : NSObject
- (CFRunLoopRef)getCFRunLoop;
@end
@interface CADisplayLink : NSObject
- (_Bool)isPaused;
@end
@interface UIScrollView : NSObject
- (void)_smoothScrollDisplayLink:(CADisplayLink *)link;
@end

static const double period = 1. / 60;
static char key;

@interface IUWPScrollClock : NSObject {
@public
    UIScrollView *view;
    CFRunLoopTimerRef timer;
    double time;
}
@end
@implementation IUWPScrollClock
- (void)dealloc {
    if (timer) {
        CFRunLoopTimerInvalidate(timer);
        CFRelease(timer);
    }
    [view release];
    [super dealloc];
}
@end

static IUWPScrollClock *clockFor(id link) {
    return objc_getAssociatedObject(link, &key);
}

static void pulse(CFRunLoopTimerRef timer, void *context) {
    @autoreleasepool {
        CADisplayLink *link = (id)context;
        IUWPScrollClock *clock = clockFor(link);
        if (!clock || clock->timer != timer || [link isPaused]) return;
        // The last callback can invalidate the link and release its target.
        [link retain];
        [clock retain];
        clock->time = CACurrentMediaTime();
        [clock->view _smoothScrollDisplayLink:link];
        [clock release];
        [link release];
    }
}

static id (*makeLink)(id, SEL, id, id, SEL);
static void (*addLink)(id, SEL, NSRunLoop *, id);
static void (*removeLink)(id, SEL, NSRunLoop *, id);
static void (*invalidateLink)(id, SEL);
static double (*timestamp)(id, SEL), (*targetTimestamp)(id, SEL), (*duration)(id, SEL);

static id create(id cls, SEL cmd, id display, id target, SEL action) {
    id link = makeLink(cls, cmd, display, target, action);
    if (link && action == @selector(_smoothScrollDisplayLink:) &&
        [target isKindOfClass:objc_getClass("UIScrollView")] && CFRunLoopGetCurrent() == CFRunLoopGetMain()) {
        IUWPScrollClock *clock = [IUWPScrollClock new];
        CFRunLoopTimerContext context = {.info = link};
        clock->view = [target retain];
        clock->time = CACurrentMediaTime();
        clock->timer = CFRunLoopTimerCreate(0, CFAbsoluteTimeGetCurrent() + period, period, 0, 0, pulse, &context);
        if (clock->timer) objc_setAssociatedObject(link, &key, clock, 1); // RETAIN_NONATOMIC
        [clock release];
    }
    return link;
}

// Keep the original scheduling and ownership. The timer borrows its link,
// is owned by the associated clock, and follows the same run-loop modes.
static void add(id link, SEL cmd, NSRunLoop *loop, id mode) {
    addLink(link, cmd, loop, mode);
    IUWPScrollClock *clock = clockFor(link);
    if (clock && [loop getCFRunLoop] == CFRunLoopGetMain())
        CFRunLoopAddTimer(CFRunLoopGetMain(), clock->timer, (CFStringRef)mode);
}

static void removeMode(id link, SEL cmd, NSRunLoop *loop, id mode) {
    IUWPScrollClock *clock = clockFor(link);
    if (clock && [loop getCFRunLoop] == CFRunLoopGetMain())
        CFRunLoopRemoveTimer(CFRunLoopGetMain(), clock->timer, (CFStringRef)mode);
    removeLink(link, cmd, loop, mode);
}

static void invalidate(id link, SEL cmd) {
    IUWPScrollClock *clock = clockFor(link);
    if (clock) {
        CFRunLoopTimerInvalidate(clock->timer);
        objc_setAssociatedObject(link, &key, 0, 0);
    }
    invalidateLink(link, cmd);
}

static double current(id link, SEL cmd) {
    IUWPScrollClock *clock = clockFor(link);
    return clock ? clock->time : timestamp(link, cmd);
}
static double next(id link, SEL cmd) {
    IUWPScrollClock *clock = clockFor(link);
    return clock ? clock->time + period : targetTimestamp(link, cmd);
}
static double interval(id link, SEL cmd) {
    return clockFor(link) ? period : duration(link, cmd);
}

void iuwp_install_scroll_clock(void) {
    Class cls = objc_getClass("CADisplayLink");
    if (!cls || makeLink) return;
    void *factory = class_getClassMethod(cls, @selector(displayLinkWithDisplay:target:selector:));
    void *schedule = class_getInstanceMethod(cls, @selector(addToRunLoop:forMode:));
    void *unschedule = class_getInstanceMethod(cls, @selector(removeFromRunLoop:forMode:));
    void *stop = class_getInstanceMethod(cls, @selector(invalidate));
    void *time = class_getInstanceMethod(cls, @selector(timestamp));
    void *target = class_getInstanceMethod(cls, @selector(targetTimestamp));
    void *length = class_getInstanceMethod(cls, @selector(duration));
    if (!factory || !schedule || !unschedule || !stop || !time || !target || !length ||
        !class_getInstanceMethod(cls, @selector(isPaused))) return;
    addLink = method_setImplementation(schedule, add);
    removeLink = method_setImplementation(unschedule, removeMode);
    invalidateLink = method_setImplementation(stop, invalidate);
    timestamp = method_setImplementation(time, current);
    targetTimestamp = method_setImplementation(target, next);
    duration = method_setImplementation(length, interval);
    makeLink = method_setImplementation(factory, create);
}
