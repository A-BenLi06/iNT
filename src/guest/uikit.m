// SPDX-License-Identifier: GPL-3.0-or-later
// ARM64 guest bridge. UIKit owns the application, its delegates and its run loop.
#include "present.h"
#include "runloop.h"

extern int iuwp_present_windows(void);
extern int iuwp_deliver_pointer(void *, const IuwpPointer *);
extern char *getenv(const char *);
extern int strcmp(const char *, const char *);
extern Class objc_getClass(const char *);
extern id const UIApplicationDidBecomeActiveNotification;

__attribute__((objc_root_class))
@interface NSObject
+ (Class)class;
- (_Bool)respondsToSelector:(SEL)selector;
@end
@interface NSNotificationCenter : NSObject
+ (instancetype)defaultCenter;
- (void)addObserver:(id)observer selector:(SEL)method name:(id)name object:(id)sender;
@end
@interface NSArray : NSObject
- (unsigned long)count;
- (id)objectAtIndex:(unsigned long)index;
@end
@interface NSSet : NSObject
- (NSArray *)allObjects;
@end
@interface UIWindow : NSObject
- (_Bool)isKeyWindow;
- (_Bool)isHidden;
- (double)alpha;
@end
@interface UIWindowScene : NSObject
- (NSArray *)windows;
@end
@interface UIApplication : NSObject
+ (instancetype)sharedApplication;
- (NSSet *)connectedScenes;
- (NSArray *)windows;
@end

// Opt in through the application's principal class, leaving UIKit unchanged.
@interface IUWPLocalApplication : UIApplication
@end
@implementation IUWPLocalApplication
+ (_Bool)rendersLocally { return 1; }
@end

static _Bool trace, needsFrame;
#define TRACE(s) do { if (trace) write(2, "iUWPUIKit " s "\n", sizeof("iUWPUIKit " s)); } while (0)

static UIWindow *keyWindow(NSArray *windows) {
    unsigned long count = [windows count];
    for (unsigned long i = 0; i < count; ++i) {
        UIWindow *window = [windows objectAtIndex:i];
        if ([window isKeyWindow] && ![window isHidden] && [window alpha] > 0) return window;
    }
    return 0;
}

static UIWindow *inputWindow(void) {
    UIApplication *app = [UIApplication sharedApplication];
    NSArray *scenes = [[app connectedScenes] allObjects];
    unsigned long count = [scenes count];
    for (unsigned long i = 0; i < count; ++i) {
        UIWindowScene *scene = [scenes objectAtIndex:i];
        if (![scene respondsToSelector:@selector(windows)]) continue;
        UIWindow *window = keyWindow([scene windows]);
        if (window) return window;
    }
    return keyWindow([app windows]);
}

static void tick(CFRunLoopTimerRef timer, void *context) {
    // touch.m retains the original window from DOWN through UP or CANCEL.
    static UIWindow *contact;
    static double nextRefresh;
    @autoreleasepool {
        UIWindow *window = contact ? contact : inputWindow();
        if (!window) {
            needsFrame = 1;
            return;
        }
        // The host coalesces motion. Deliver one sample per turn so UIKit can
        // process deferred actions and paint each edge of a short tap.
        IuwpPointer pointer;
        int status = iuwp_poll_pointer(&pointer);
        if (status > 0) {
            if (iuwp_deliver_pointer(window, &pointer)) {
                contact = 0;
                TRACE("pointer delivery failed");
            } else {
                contact = pointer.phase == IUWP_POINTER_DOWN || pointer.phase == IUWP_POINTER_MOVE
                    ? window : 0;
            }
        }
        double start = CFAbsoluteTimeGetCurrent();
        if (!needsFrame && status <= 0 && start < nextRefresh) return;
        if (iuwp_present_windows()) return; // The scene may still be attaching.
        if (needsFrame) TRACE("frame submitted");
        needsFrame = 0;
        // Keep sampling independent app changes, backing off on slow CPU renders.
        double finish = CFAbsoluteTimeGetCurrent();
        nextRefresh = finish + 0.5 + 4 * (finish - start);
    }
}

@interface IUWPDisplayObserver : NSObject
+ (void)activated:(id)notification;
@end
@implementation IUWPDisplayObserver
+ (void)activated:(id)notification {
    static CFRunLoopTimerRef timer;
    TRACE("active");
    needsFrame = 1;
    if (timer) return;
    timer = CFRunLoopTimerCreate(0, CFAbsoluteTimeGetCurrent(), 1. / 30, 0, 0, tick, 0);
    if (!timer) {
        TRACE("timer creation failed");
        return;
    }
    CFRunLoopAddTimer(CFRunLoopGetMain(), timer, kCFRunLoopDefaultMode);
    CFRelease(timer); // Owned by the main loop.
}
@end

__attribute__((constructor))
static void observeApplication(void) {
    const char *value = getenv("IUWP_TRACE");
    trace = value && !strcmp(value, "1");
    TRACE("loaded");
    @autoreleasepool {
        NSNotificationCenter *center = [objc_getClass("NSNotificationCenter") defaultCenter];
        [center addObserver:[IUWPDisplayObserver class] selector:@selector(activated:)
                       name:UIApplicationDidBecomeActiveNotification object:0];
    }
}
