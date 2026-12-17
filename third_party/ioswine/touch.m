// MIT, Copyright (c) 2026 ioswine contributors. See LICENSE.
// Single-contact delivery adapted from libsystem_kernel/src/touch.c,
// revision 6abc931e37d9c687ef03eb7d73f2ecf081ef236a.
#include "../../src/guest/present.h"

typedef struct { double x, y; } CGPoint;
typedef struct { CGPoint origin; struct { double width, height; } size; } CGRect;
typedef struct { uint32_t numer, denom; } Timebase;
typedef struct __IOHIDEvent *HIDEvent;

extern int pthread_main_np(void);
extern int mach_timebase_info(Timebase *);
extern Class objc_getClass(const char *);
extern void CFRelease(const void *);
extern HIDEvent IOHIDEventCreateDigitizerEvent(void *, uint64_t, uint32_t, uint32_t, uint32_t,
    uint32_t, uint32_t, double, double, double, double, double, uint32_t, uint32_t, uint32_t);
extern HIDEvent IOHIDEventCreateDigitizerFingerEvent(void *, uint64_t, uint32_t, uint32_t,
    uint32_t, double, double, double, double, double, uint32_t, uint32_t, uint32_t);
extern void IOHIDEventAppendEvent(HIDEvent, HIDEvent, uint32_t);
extern void IOHIDEventSetFloatValue(HIDEvent, uint32_t, double);
extern void IOHIDEventSetSenderID(HIDEvent, uint64_t);
extern void BKSHIDEventSetDigitizerInfo(HIDEvent, uint32_t, uint8_t, uint8_t, void *, double, float);

@class UIView, UIEvent;
__attribute__((objc_root_class))
@interface NSObject
+ (instancetype)new;
- (instancetype)retain;
- (void)release;
- (_Bool)respondsToSelector:(SEL)selector;
@end
@interface UIWindow : NSObject
- (CGRect)bounds;
- (unsigned)_contextId;
- (UIView *)hitTest:(CGPoint)point withEvent:(UIEvent *)event;
@end
@interface UIApplication : NSObject
+ (instancetype)sharedApplication;
- (UIEvent *)_touchesEventForWindow:(UIWindow *)window;
- (void)sendEvent:(UIEvent *)event;
@end
@interface UITouch : NSObject
- (UIView *)view;
- (long)phase;
- (void)setWindow:(UIWindow *)window;
- (void)setView:(UIView *)view;
- (void)setPhase:(long)phase;
- (void)setTimestamp:(double)time;
- (void)setInitialTouchTimestamp:(double)time;
- (void)_setLocationInWindow:(CGPoint)point resetPrevious:(_Bool)reset;
- (void)_setIsFirstTouchForView:(_Bool)first;
- (void)_setHidEvent:(HIDEvent)finger;
- (void)setTapCount:(unsigned long)count;
@end
@interface UIEvent : NSObject
- (void)_clearTouches;
- (void)_setHIDEvent:(HIDEvent)hand;
- (void)_setTimestamp:(double)time;
- (void)_addTouch:(UITouch *)touch forDelayedDelivery:(_Bool)delayed;
- (void)_removeTouch:(UITouch *)touch;
@end

enum { began, moved, stationary, ended, cancelled };
enum {
    handType = 3, collection = 2, displayIntegrated = 0x80000,
    rangeMask = 1, touchMask = 2, positionMask = 4, cancelMask = 0x80,
    majorRadius = 0xb0014, minorRadius = 0xb0015
};

// Main thread only. A missed press owns the pointer until release, but has
// no UITouch. Entering a view during that gesture must not start a new one.
static struct {
    UIWindow *window;
    UITouch *touch;
    uint32_t pointer;
    double start;
} active;

static _Bool methods(id object, const SEL *required) {
    for (; *required; ++required)
        if (![object respondsToSelector:*required]) return 0;
    return 1;
}

static void releaseTouch(void) {
    [active.touch release];
    active.touch = 0;
}

static _Bool machTicks(uint64_t ns, uint64_t *ticks) {
    static Timebase clock;
    if (!clock.numer && mach_timebase_info(&clock)) return 0;
    if (!clock.numer || !clock.denom) return 0;
    // Avoid overflowing ns * denom before the division.
    uint64_t whole = ns / clock.numer;
    uint64_t part = (ns % clock.numer) * clock.denom / clock.numer;
    if (whole > (UINT64_MAX - part) / clock.denom) return 0;
    *ticks = whole * clock.denom + part;
    return 1;
}

static int deliver(const IuwpPointer *p, long phase, HIDEvent hand, HIDEvent finger) {
    UIWindow *window = active.window;
    UIApplication *app = [UIApplication sharedApplication];
    if (![app respondsToSelector:@selector(_touchesEventForWindow:)]) return -1;
    UIEvent *event = [app _touchesEventForWindow:window];
    UITouch *touch = active.touch;
    if (!methods(event, (SEL[]){@selector(_clearTouches), @selector(_setHIDEvent:),
            @selector(_setTimestamp:), @selector(_addTouch:forDelayedDelivery:),
            @selector(_removeTouch:), 0})) return -1;
    if (phase == began) {
        if (!methods(touch, (SEL[]){@selector(setWindow:), @selector(setView:),
                @selector(setPhase:), @selector(setTimestamp:), @selector(setInitialTouchTimestamp:),
                @selector(_setLocationInWindow:resetPrevious:), @selector(_setIsFirstTouchForView:),
                @selector(_setHidEvent:), @selector(setTapCount:), 0})) return -1;
        [touch setWindow:window];
    }
    CGRect b = [window bounds];
    CGPoint point = {b.origin.x + p->x * b.size.width, b.origin.y + p->y * b.size.height};
    double now = p->time_ns / 1e9;
    [touch setPhase:phase];
    [touch setTimestamp:now];
    [touch _setLocationInWindow:point resetPrevious:phase == began];
    [touch _setHidEvent:finger];
    [event _clearTouches];
    [event _setHIDEvent:hand];
    [event _setTimestamp:now];
    if (phase == began) {
        [touch _setIsFirstTouchForView:1];
        [touch setInitialTouchTimestamp:active.start];
        [touch setTapCount:1];
        UIView *hit = [window hitTest:point withEvent:event];
        if (!hit) {
            releaseTouch();
            return 0;
        }
        [touch setView:hit];
    }
    [event _addTouch:touch forDelayedDelivery:0];
    [app sendEvent:event];
    // UIKit may cancel the contact synchronously during dispatch.
    long current = [touch phase];
    if (current == began || current == moved) [touch setPhase:stationary];
    if (current == ended || current == cancelled) {
        [event _removeTouch:touch];
        releaseTouch();
    }
    return 0;
}

static int digitizer(const IuwpPointer *p, long phase) {
    uint64_t ticks;
    if (!machTicks(p->time_ns, &ticks)) return -1;
    unsigned pressed = phase == began || phase == moved;
    unsigned mask = phase == moved ? positionMask : rangeMask | touchMask;
    if (phase == began) mask |= positionMask;
    if (phase == cancelled) mask |= cancelMask;
    HIDEvent hand = IOHIDEventCreateDigitizerEvent(0, ticks, handType, 0, 0, mask, 0,
        p->x, p->y, 0, 0, 0, 1, pressed, collection | displayIntegrated);
    if (!hand) return -1;
    // One physical finger slot. ioswine uses slot + 2 as its path identity.
    HIDEvent finger = IOHIDEventCreateDigitizerFingerEvent(0, ticks, 0, 2, mask,
        p->x, p->y, 0, pressed, 0, pressed, pressed, displayIntegrated);
    if (!finger) {
        CFRelease(hand);
        return -1;
    }
    unsigned context = [active.window respondsToSelector:@selector(_contextId)] ? [active.window _contextId] : 0;
    if (context) {
        BKSHIDEventSetDigitizerInfo(hand, context, 0, 0, 0, active.start, 1);
        IOHIDEventSetSenderID(hand, context);
    }
    IOHIDEventSetFloatValue(finger, majorRadius, 0);
    IOHIDEventSetFloatValue(finger, minorRadius, 0);
    IOHIDEventAppendEvent(hand, finger, 0);
    int result = deliver(p, phase, hand, finger);
    CFRelease(finger);
    CFRelease(hand);
    return result;
}

// Borrow the hit-test target while UIKit still owns the current touch.
void *iuwp_touched_view(void) {
    return active.touch && [active.touch phase] != cancelled ? [active.touch view] : 0;
}

int iuwp_deliver_pointer(void *window, const IuwpPointer *event) {
    if (!window || !event || !pthread_main_np() ||
        !(event->x >= 0 && event->x <= 1 && event->y >= 0 && event->y <= 1)) return -1;
    long phase;
    switch (event->phase) {
        case IUWP_POINTER_DOWN: phase = began; break;
        case IUWP_POINTER_MOVE: phase = moved; break;
        case IUWP_POINTER_UP: phase = ended; break;
        case IUWP_POINTER_CANCEL: phase = cancelled; break;
        default: return -1;
    }
    @autoreleasepool {
        if (phase == began) {
            if (active.window) return -1;
            active.touch = [objc_getClass("UITouch") new];
            if (!active.touch) return -1;
            active.window = [(UIWindow *)window retain];
            active.pointer = event->id;
            active.start = event->time_ns / 1e9;
        } else {
            if (active.window != window || active.pointer != event->id) return -1;
            // A recognizer can also cancel a touch between pointer samples.
            long previous = [active.touch phase];
            if (previous == ended || previous == cancelled) releaseTouch();
        }
        int result = active.touch ? digitizer(event, phase) : 0;
        if (result || phase == ended || phase == cancelled) {
            if (active.touch) releaseTouch();
            [active.window release];
            active.window = 0;
        }
        return result;
    }
}
