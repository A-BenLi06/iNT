// SPDX-License-Identifier: GPL-3.0-or-later
// Input timing based on ioswine libsystem_kernel/src/{touch,snapshot}.c (MIT,
// Copyright (c) 2026 ioswine contributors, see third_party/ioswine/LICENSE).
// ARM64 guest bridge. UIKit owns the application, its delegates and its run loop.
#include "present.h"
#include "picker.h"
#include "runloop.h"

extern _Bool iuwp_capture_edges;
extern _Bool iuwp_wheel(void *window, const IuwpInput *event, _Bool refill);
extern _Bool iuwp_composed_pan(void *window, uint32_t frame);
extern IuwpList iuwp_list_bounds(void *, double, unsigned, void **);
extern IuwpList (*iuwp_list_hint)(void *, double, unsigned, void **);
extern int iuwp_compose_windows(_Bool *animating, _Bool preview, _Bool yieldToWheel);
extern double CACurrentMediaTime(void);
extern void iuwp_install_scroll_clock(void);
extern void iuwp_install_groups(void);
extern void iuwp_install_webkit(_Bool trace);
extern void *iuwp_key_window(void);
extern int iuwp_deliver_pointer(void *, const IuwpPointer *);
extern void *iuwp_touched_view(void);
extern _Bool iuwp_web_tap(void *, void *, double, double);
extern void *iuwp_selection_candidate(void *hit);
extern void iuwp_focus_selection(void *window, void *candidate);
extern _Bool iuwp_deliver_key(void *, const IuwpInput *);
extern _Bool iuwp_ime_caret_rect(void *, double[4]);
extern _Bool (*iuwp_ime_caret_hint)(void *, double[4]);
extern char *getenv(const char *);
extern int strcmp(const char *, const char *);
extern Class objc_getClass(const char *);
extern void *class_getClassMethod(Class, SEL);
extern void *method_setImplementation(void *, void *);
extern id const UIApplicationDidBecomeActiveNotification;
extern id const UIApplicationDidEnterBackgroundNotification;
extern const unsigned long UIBackgroundTaskInvalid;

__attribute__((objc_root_class))
@interface NSObject
+ (Class)class;
- (_Bool)respondsToSelector:(SEL)selector;
@end
@interface NSNotificationCenter : NSObject
+ (instancetype)defaultCenter;
- (void)addObserver:(id)observer selector:(SEL)method name:(id)name object:(id)sender;
@end
@class NSString;
extern NSString *iuwp_private_group(void);
extern NSString *NSHomeDirectory(void);
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)bytes;
+ (instancetype)stringWithFormat:(NSString *)format, ...;
@end
@interface NSBundle : NSObject
+ (instancetype)mainBundle;
- (NSString *)bundleIdentifier;
@end
@interface NSDictionary : NSObject
+ (instancetype)dictionaryWithContentsOfFile:(NSString *)path;
- (unsigned long)count;
- (_Bool)isEqualToDictionary:(NSDictionary *)other;
@end
@interface NSUserDefaults : NSObject
+ (instancetype)standardUserDefaults;
- (NSDictionary *)persistentDomainForName:(NSString *)name;
@end
@class UIWindow;
@interface UIApplication : NSObject
+ (instancetype)sharedApplication;
- (void)terminateWithSuccess;
- (unsigned long)beginBackgroundTaskWithExpirationHandler:(id)handler;
- (unsigned long)beginBackgroundTaskWithName:(id)name expirationHandler:(id)handler;
- (void)endBackgroundTask:(unsigned long)identifier;
@end

// Opt in through the application's principal class, leaving UIKit unchanged.
@interface IUWPLocalApplication : UIApplication
@end
@implementation IUWPLocalApplication
+ (_Bool)rendersLocally { return 1; }
// The desktop window owns this process for its lifetime. It has no
// RunningBoard service to grant or expire a background execution lease.
// Frameworks such as Core Data ask the application before requesting one.
- (_Bool)respondsToSelector:(SEL)selector {
    if (selector == @selector(beginBackgroundTaskWithExpirationHandler:) ||
        selector == @selector(beginBackgroundTaskWithName:expirationHandler:) ||
        selector == @selector(endBackgroundTask:)) return 0;
    return [super respondsToSelector:selector];
}
- (unsigned long)beginBackgroundTaskWithExpirationHandler:(id)handler {
    return UIBackgroundTaskInvalid;
}
- (unsigned long)beginBackgroundTaskWithName:(id)name expirationHandler:(id)handler {
    return UIBackgroundTaskInvalid;
}
- (void)endBackgroundTask:(unsigned long)identifier {}
@end

static _Bool trace, interactive, needsFrame, background;
extern void (*iuwp_frame_marker)(const char *);
extern int snprintf(char *, unsigned long, const char *, ...);

// Monotonic timestamps, independent of syscall tracing. Keep guest text,
// layer names and input coordinates out of the performance log.
static void frameMarker(const char *phase) {
    static double epoch;
    double now = CACurrentMediaTime();
    if (!epoch) epoch = now;
    char line[96];
    int n = snprintf(line, sizeof line, "iUWPFrame %llu %s\n",
                     (unsigned long long)((now - epoch) * 1000000), phase);
    if (n > 0 && (unsigned)n < sizeof line) write(2, line, n);
}
static double terminateAfter, nextPreferenceCheck, scrollQuietAt;
static unsigned followups;
#define TRACE(s) do { if (trace) write(2, "iUWPUIKit " s "\n", sizeof("iUWPUIKit " s)); } while (0)

// Foundation coalesces writes to an existing domain. Even synchronize
// can return before the file changes. Compare persistent domains only,
// excluding registered defaults and command-line overrides.
static _Bool domainPending(NSString *name) {
    if (!name) return 0;
    NSDictionary *current = [[NSUserDefaults standardUserDefaults] persistentDomainForName:name];
    NSString *format = [NSString stringWithUTF8String:"%@/Library/Preferences/%@.plist"];
    NSString *path = [NSString stringWithFormat:format, NSHomeDirectory(), name];
    NSDictionary *saved = [NSDictionary dictionaryWithContentsOfFile:path];
    if (![current count] && ![saved count]) return 0;
    return !saved || ![current isEqualToDictionary:saved];
}

static _Bool preferencesPending(void) {
    // Both domains share the same close deadline. Foundation already
    // stores named suites under this installation's Library/Preferences.
    return domainPending([[NSBundle mainBundle] bundleIdentifier]) ||
           domainPending(iuwp_private_group());
}

// A synchronous bitmap can take longer than an entire swipe. Coalesce
// the main-thread scroll clock's pulses and sample the settled position.
void iuwp_scroll_step(void) {
    if (followups) scrollQuietAt = CACurrentMediaTime() + 3. / 60;
}

static void tick(CFRunLoopTimerRef timer, void *context) {
    // touch.m retains the original window from DOWN through UP or CANCEL.
    static UIWindow *contact;
    static unsigned moves;
    static IuwpInput event;
    static _Bool pending, yieldedWheel;
    static _Bool deliveringKey;
    static double nextRefresh, holdUntil, motionUntil, panUntil, panLimit;
    // A synchronous UIKit call can run a nested loop. Do not consume the
    // next key or expire a clipboard action while the first is in progress.
    if (deliveringKey) return;
    @autoreleasepool {
        if (background) {
            // Allow asynchronous writes scheduled by the scene delegates and
            // notification observers to run before UIKit tears down the app.
            if (iuwp_poll_background() == 1) {
                double now = CFAbsoluteTimeGetCurrent();
                if (!terminateAfter) terminateAfter = now + 1;
                else if (now >= terminateAfter && now >= nextPreferenceCheck) {
                    // Leave time for UIKit termination within the host's
                    // 12-second close deadline even if storage is read-only.
                    if (now < terminateAfter + 7 && preferencesPending()) {
                        if (!nextPreferenceCheck) TRACE("waiting for preferences");
                        nextPreferenceCheck = now + .4;
                        return;
                    }
                    UIApplication *app = [UIApplication sharedApplication];
                    if ([app respondsToSelector:@selector(terminateWithSuccess)]) {
                        TRACE("terminate");
                        [app terminateWithSuccess];
                    }
                }
            }
            return;
        }
        UIWindow *window = contact ? contact : iuwp_key_window();
        if (!contact && window && iuwp_update_picker(window)) {
            needsFrame = 1;
            return;
        }
        // A visible scene can draw before any window becomes key. Leave
        // input queued until the scene has a target for it.
        // Keep DOWN, UP and keyboard events on separate run-loop turns.
        int status = window ? (pending ? 1 : iuwp_poll_input(&event)) : 0;
        if (status > 0) {
            if (iuwp_frame_marker) frameMarker("input");
            pending = 0;
        }
        _Bool wheel = status > 0 && event.key == IUWP_KEY_WHEEL;
        _Bool refilled = 0;
        if (wheel) {
            deliveringKey = 1;
            _Bool changed = interactive && !contact && iuwp_wheel(window, &event, 0);
            if (iuwp_frame_marker) frameMarker(changed ? "wheel" : "wheel-ignored");
            // The offset callback itself can outlast several trackpad samples.
            // Like move history, take at most one refill before layout. This
            // timer is the only consumer and deliveringKey guards re-entry.
            if (changed && !yieldedWheel && !background && iuwp_wheel_waiting() == 1 &&
                iuwp_key_window() == window && iuwp_poll_input(&event) > 0) {
                if (event.key == IUWP_KEY_WHEEL) {
                    refilled = 1;
                    if (iuwp_frame_marker) frameMarker("input");
                    _Bool moved = iuwp_wheel(window, &event, 1);
                    if (iuwp_frame_marker) frameMarker(moved ? "wheel" : "wheel-ignored");
                } else {
                    pending = 1;
                }
            }
            deliveringKey = 0;
            if (changed) {
                // Wheel offsets are synchronous and have no inertial tail.
                // Keep one refresh for layout changes and list-edge capture,
                // preserving any pending tap/keyboard refreshes.
                if (!followups) followups = 1;
            } else if (!yieldedWheel) return;
            needsFrame = 1;
        } else if (status > 0) {
            if (event.key) {
                deliveringKey = 1;
                _Bool handled = event.key == IUWP_INPUT_DOCUMENT_DROP ?
                    iuwp_open_dropped_documents(iuwp_key_window()) :
                    iuwp_deliver_key(contact ? iuwp_key_window() : window, &event);
                deliveringKey = 0;
                if (!handled) TRACE("input ignored");
                else if (interactive) followups = 2;
                needsFrame = 1;
                return;
            }
            if (event.pointer.phase == IUWP_POINTER_DOWN) {
                moves = 0;
                panUntil = panLimit = 0;
            }
            if (event.pointer.phase == IUWP_POINTER_MOVE) {
                // Like ioswine touch.c, dispatch the queued history together.
                // A slow bitmap capture between the first two moves can turn
                // a pan into a long press.
                uint32_t finger = event.pointer.id;
                // The host can refill its four samples while UIKit handles
                // the first batch. Drain at most one refill per timer turn.
                unsigned limit = interactive ? 2 * IUWP_MOVE_HISTORY : IUWP_MOVE_HISTORY;
                for (unsigned i = 0; i < limit; ++i) {
                    if (iuwp_deliver_pointer(window, &event.pointer)) {
                        contact = 0;
                        TRACE("move delivery failed");
                        return;
                    }
                    needsFrame = 1;
                    if (moves < 2) ++moves;
                    if (iuwp_poll_input(&event) <= 0) break;
                    if (i + 1 == limit || event.key ||
                        event.pointer.phase != IUWP_POINTER_MOVE || event.pointer.id != finger) {
                        pending = 1;
                        break;
                    }
                }
                if (!interactive || !contact || moves < 2) return;
                if (!pending) {
                    // UIKit still receives every input. Only defer the model
                    // snapshot while the same list is moving on the host.
                    // A pause, release or the hard deadline forces a redraw.
                    if (event.composedListFrame && iuwp_composed_pan(window, event.composedListFrame)) {
                        double now = CACurrentMediaTime();
                        if (!panLimit) panLimit = now + 1.5;
                        if (now < panLimit) {
                            panUntil = now + .12;
                            if (iuwp_frame_marker) frameMarker("composed-pan");
                            return;
                        }
                    }
                    panUntil = panLimit = 0;
                    // Preview a live pan once UIKit has seen the initial pair.
                    if (iuwp_frame_marker) frameMarker("preview");
                    // Keep needsFrame set for a full-size redraw if held.
                    int result = iuwp_compose_windows(0, 1, 0);
                    if (iuwp_frame_marker) frameMarker(result ? "deferred" : "submitted");
                    return;
                }
                // Finish the same drag before the run loop spends a turn
                // laying out its intermediate position. Keep all other input
                // queued, including cancellation and the next batch of moves.
                if (event.key || event.pointer.phase != IUWP_POINTER_UP ||
                    event.pointer.id != finger) return;
                pending = 0;
            }
            void *hit = !moves && event.pointer.phase == IUWP_POINTER_UP ? iuwp_touched_view() : 0;
            IuwpPointer delivery = event.pointer;
            if (hit && iuwp_web_tap(window, hit, delivery.x, delivery.y)) {
                // The DOM already received the click. End UIKit's contact
                // without generating a second activation.
                delivery.phase = IUWP_POINTER_CANCEL;
                hit = 0;
            }
            void *candidate = hit ? iuwp_selection_candidate(hit) : 0;
            if (iuwp_deliver_pointer(window, &delivery)) {
                contact = 0;
                static const char failure[] = "iUWPUIKit pointer delivery failed\n";
                write(2, failure, sizeof failure - 1);
            } else if (event.pointer.phase == IUWP_POINTER_UP || event.pointer.phase == IUWP_POINTER_CANCEL) {
                if (candidate) iuwp_focus_selection(window, candidate);
                if (interactive && event.pointer.phase == IUWP_POINTER_UP) {
                    TRACE("pointer up");
                    if (iuwp_frame_marker) frameMarker("released");
                    followups = 2;
                }
                contact = 0;
                needsFrame = 1;
                // A pan already updated the view. Start the first redraw
                // now, leaving the normal follow-ups for deceleration.
                if (!interactive || moves < 2 || event.pointer.phase != IUWP_POINTER_UP) return;
            } else {
                contact = window;
                // Let a queued UP reach UIKit before an expensive screenshot
                // turns a quick click into a long press on a slow host.
                if (event.pointer.phase == IUWP_POINTER_DOWN) {
                    if (interactive) {
                        // Match ioswine touch.c's 300 ms tap hold threshold.
                        // Keep polling for release even when a real mouse
                        // press spans multiple turns of the UIKit run loop.
                        holdUntil = CACurrentMediaTime() + .3;
                        TRACE("pointer down");
                    }
                    needsFrame = 1;
                    return;
                }
            }
        }
        double start = interactive ? CACurrentMediaTime() : CFAbsoluteTimeGetCurrent();
        if (contact && !status && start < panUntil && start < panLimit) return;
        panUntil = panLimit = 0;
        if (interactive && contact && !moves && start < holdUntil) return;
        if (!needsFrame && status <= 0) {
            if (start < nextRefresh) return;
            // A long deceleration must not postpone feedback indefinitely.
            if (start < scrollQuietAt && start < nextRefresh + .5) return;
        }
        scrollQuietAt = 0;
        // Host input starts a short sampling interval. A blinking caret or a
        // repeating animation must not keep the software renderer busy forever.
        if (needsFrame && followups && !contact) motionUntil = start + 1.25;
        _Bool motion = 0;
        _Bool sample = interactive && followups && !contact && start < motionUntil;
        // Retry next turn while the scene attaches or a transition starts.
        if (iuwp_frame_marker) frameMarker("compose");
        // Keep speculative work out of launch and immediate input feedback.
        iuwp_capture_edges = interactive && !needsFrame && !contact && followups < 2;
        // A non-animated wheel offset is already in the model. Submit it
        // at full scale, then inspect any resulting animations on refresh.
        // Always paint after one deferral, even if the next delta cancels.
        // An idle refresh can also become stale while UIKit lays out the list.
        // The queue only matches a wheel at the last consumed wheel position.
        _Bool yieldToWheel = !yieldedWheel && !refilled && (wheel || iuwp_capture_edges);
        int result = iuwp_compose_windows(sample && !wheel ? &motion : 0, 0, yieldToWheel);
        if (result == IUWP_DEFER_WHEEL) yieldedWheel = 1;
        else if (!result) yieldedWheel = 0;
        iuwp_capture_edges = 0;
        if (iuwp_frame_marker) frameMarker(result ? "deferred" : "submitted");
        if (result) return;
        if (needsFrame) TRACE("frame submitted");
        else if (motion) TRACE("animation frame submitted");
        else if (followups) {
            TRACE("idle frame submitted after input");
            --followups;
            if (!followups && iuwp_frame_marker) frameMarker("settled");
        } else TRACE("idle frame submitted");
        needsFrame = 0;
        // Like ioswine's snapshot.c, sample briefly after a user action.
        // Bound that tail by frame count even on slow hosts. Scripted
        // --wait-frames retains the original idle cadence.
        double finish = interactive ? CACurrentMediaTime() : CFAbsoluteTimeGetCurrent();
        double delay = (wheel || followups == 2) ? .1 : followups ? .35 : .5 + 4 * (finish - start);
        // A sampled frame never consumes a final refresh. Always allow a
        // model frame after the animation settles or sampling times out.
        nextRefresh = motion ? finish : finish + delay;
    }
}

@interface IUWPDisplayObserver : NSObject
+ (void)activated:(id)notification;
+ (void)enteredBackground:(id)notification;
@end
@implementation IUWPDisplayObserver
+ (void)enteredBackground:(id)notification {
    TRACE("background");
    background = 1;
    followups = 0;
    scrollQuietAt = 0;
}
+ (void)activated:(id)notification {
    static CFRunLoopTimerRef timer;
    TRACE("active");
    iuwp_install_photos(trace);
    iuwp_install_webkit(trace);
    background = 0;
    terminateAfter = 0;
    nextPreferenceCheck = 0;
    needsFrame = 1;
    if (timer) return;
    timer = CFRunLoopTimerCreate(0, CFAbsoluteTimeGetCurrent(), 1. / 30, 0, 0, tick, 0);
    if (!timer) {
        TRACE("timer creation failed");
        return;
    }
    // UIKit switches to tracking mode when a scroll view takes the drag.
    // The input timer must still deliver the release in that mode.
    CFRunLoopAddTimer(CFRunLoopGetMain(), timer, kCFRunLoopCommonModes);
    CFRelease(timer); // Owned by the main loop.
}
@end

// Based on ioswine 6abc931e snapshot.c's renders_locally_install. UIKit
// creates real local CAContexts even if SwiftUI supplies its own principal.
static _Bool applicationRendersLocally(id application, SEL selector) {
    (void)application;
    (void)selector;
    return 1;
}

static void installLocalRendering(void) {
    Class application = objc_getClass("UIApplication");
    void *method = application ? class_getClassMethod(application, @selector(rendersLocally)) : 0;
    if (method) method_setImplementation(method, applicationRendersLocally);
}

__attribute__((constructor))
static void observeApplication(void) {
    const char *value = getenv("IUWP_TRACE");
    trace = value && !strcmp(value, "1");
    value = getenv("IUWP_FRAME_TIMING");
    if (value && !strcmp(value, "1")) {
        iuwp_frame_marker = frameMarker;
        frameMarker("loaded");
    }
    value = getenv("IUWP_INTERACTIVE");
    interactive = value && !strcmp(value, "1");
    if (interactive) {
        iuwp_list_hint = iuwp_list_bounds;
        iuwp_ime_caret_hint = iuwp_ime_caret_rect;
    }
    TRACE("loaded");
    @autoreleasepool {
        installLocalRendering();
        iuwp_install_scroll_clock();
        iuwp_install_photos(trace);
        iuwp_install_webkit(trace);
        iuwp_install_groups();
        NSNotificationCenter *center = [objc_getClass("NSNotificationCenter") defaultCenter];
        [center addObserver:[IUWPDisplayObserver class] selector:@selector(activated:)
                       name:UIApplicationDidBecomeActiveNotification object:0];
        [center addObserver:[IUWPDisplayObserver class] selector:@selector(enteredBackground:)
                       name:UIApplicationDidEnterBackgroundNotification object:0];
    }
}
