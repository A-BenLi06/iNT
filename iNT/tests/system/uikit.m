// Declarations only. The implementation comes from the installed iOS shared cache.
#include "pattern.h"
#include "../../src/guest/runloop.h"
#include "../../src/guest/present.h"
extern int iuwp_present_windows(void);
extern int iuwp_deliver_pointer(void *window, const IuwpPointer *event);
extern int strcmp(const char *, const char *);
extern void exit(int);
extern int open(const char *, int, ...);
extern long read(int, void *, unsigned long);
extern int close(int);
static _Bool singleFrame, untilTap, dirty, tapped, checkForeground;
extern const unsigned long UIBackgroundTaskInvalid;
extern Class objc_getClass(const char *);
#define LOG(s) ((void)write(1, s "\n", sizeof(s)))

@interface NSString : NSObject
@end
extern NSString *NSStringFromClass(Class);
@class NSDictionary;
@interface NSSet : NSObject
- (id)anyObject;
@end
typedef struct { double x, y; } CGPoint;
@class UIEvent;
@interface UITouch : NSObject
- (CGPoint)locationInView:(UIView *)view;
@end
@interface UIView (ChartLayout)
- (CGRect)frame;
- (void)setUserInteractionEnabled:(_Bool)enabled;
@end

// Relative files live in the app's own home. Only commit a completed tap.
_Static_assert(barCount <= 8, "one bit per bar");
static const char selectionPath[] = "bars";
static unsigned char readSelection(void) {
    int fd = open(selectionPath, 0);
    if (fd < 0) return 0;
    unsigned char bytes[2];
    long n = read(fd, bytes, sizeof bytes);
    close(fd);
    return n == 1 && bytes[0] < (1u << barCount) ? bytes[0] : 0;
}

static _Bool saveSelection(unsigned char mask) {
    enum { writeOnly = 1, create = 0x200, truncate = 0x400 };
    int fd = open(selectionPath, writeOnly | create | truncate, 0600);
    if (fd < 0) return 0;
    long n = write(fd, &mask, 1);
    return !close(fd) && n == 1;
}

@interface BarChart : UIView {
    UIView *bars[barCount]; // Owned by the view hierarchy.
    unsigned char selected, shown;
}
- (void)prepare:(CGRect)bounds;
@end
@implementation BarChart
- (void)showMask:(unsigned char)next {
    unsigned changed = shown ^ next;
    if (!changed) return;
    for (int i = 0; i < barCount; ++i) {
        if (!(changed & (1u << i))) continue;
        bars[i].backgroundColor = next & (1u << i)
            ? [UIColor colorWithRed:1 green:.68 blue:.08 alpha:1] : barColor(i);
    }
    shown = next;
    dirty = 1;
}
- (void)prepare:(CGRect)bounds {
    pattern(self, bounds, bars);
    for (int i = 0; i < barCount; ++i) [bars[i] setUserInteractionEnabled:0];
    selected = readSelection();
    [self showMask:selected];
}
- (void)preview:(NSSet *)touches {
    CGPoint p = [[touches anyObject] locationInView:self];
    for (int i = 0; i < barCount; ++i) {
        CGRect r = [bars[i] frame];
        if (p.x >= r.x && p.x < r.x + r.width && p.y >= r.y && p.y < r.y + r.height) {
            [self showMask:selected ^ (1u << i)];
            return;
        }
    }
    [self showMask:selected];
}
- (void)touchesBegan:(NSSet *)touches withEvent:(UIEvent *)event {
    if (untilTap) LOG("UIView touchesBegan");
    [self preview:touches];
}
- (void)touchesMoved:(NSSet *)touches withEvent:(UIEvent *)event {
    [self preview:touches];
}
- (void)touchesEnded:(NSSet *)touches withEvent:(UIEvent *)event {
    if (untilTap) LOG("UIView touchesEnded");
    [self preview:touches];
    if (shown != selected) {
        if (!saveSelection(shown)) { LOG("Cannot save selection"); exit(5); }
        selected = shown;
    }
    tapped = 1;
}
- (void)touchesCancelled:(NSSet *)touches withEvent:(UIEvent *)event {
    [self showMask:selected];
}
@end

static void pollInput(CFRunLoopTimerRef timer, void *context) {
    // Bound each pass so movement cannot starve other main-loop sources.
    for (unsigned i = 0; i < 16; ++i) {
        IuwpPointer pointer;
        int status = iuwp_poll_pointer(&pointer);
        if (!status) break;
        if (status < 0 || iuwp_deliver_pointer(context, &pointer)) {
            LOG("Pointer delivery failed");
            exit(4);
        }
    }
    if (dirty && iuwp_present_windows()) exit(3);
    dirty = 0;
    if (untilTap && tapped) exit(0);
}

@interface UIApplication : NSObject
- (NSSet *)connectedScenes;
- (_Bool)respondsToSelector:(SEL)selector;
- (unsigned long)beginBackgroundTaskWithExpirationHandler:(id)handler;
- (unsigned long)beginBackgroundTaskWithName:(id)name expirationHandler:(id)handler;
- (void)endBackgroundTask:(unsigned long)identifier;
@end
// This probe renders its own window locally using the guest display bridge.
@interface LocalApplication : UIApplication
@end
@implementation LocalApplication
+ (_Bool)rendersLocally { return 1; }
@end
@interface UICoordinateSpace : NSObject
- (CGRect)bounds;
@end
@interface UIWindowScene : NSObject
- (UICoordinateSpace *)coordinateSpace;
@end
@interface UIViewController : NSObject
@property(nonatomic, retain) UIView *view;
@end
@interface UIWindow : UIView
- (instancetype)initWithWindowScene:(UIWindowScene *)scene;
@property(nonatomic, retain) UIViewController *rootViewController;
- (void)makeKeyAndVisible;
@end
@protocol UIApplicationDelegate
@optional
@property(nonatomic, retain) UIWindow *window;
- (_Bool)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)options;
@end
extern int UIApplicationMain(int, char **, NSString *, NSString *);

@interface IUWPDelegate : NSObject <UIApplicationDelegate>
@property(nonatomic, retain) UIWindow *window;
@end

@implementation IUWPDelegate
- (_Bool)application:(UIApplication *)app didFinishLaunchingWithOptions:(NSDictionary *)options {
    LOG("UIApplicationDelegate didFinishLaunching");
    if (checkForeground) {
        if (![app respondsToSelector:@selector(connectedScenes)] ||
            [app respondsToSelector:@selector(beginBackgroundTaskWithExpirationHandler:)] ||
            [app respondsToSelector:@selector(beginBackgroundTaskWithName:expirationHandler:)] ||
            [app respondsToSelector:@selector(endBackgroundTask:)]) exit(5);
        if ([app beginBackgroundTaskWithExpirationHandler:0] != UIBackgroundTaskInvalid ||
            [app beginBackgroundTaskWithName:0 expirationHandler:0] != UIBackgroundTaskInvalid) exit(6);
        [app endBackgroundTask:UIBackgroundTaskInvalid];
        LOG("foreground only");
        exit(42);
    }
    UIWindowScene *scene = [[app connectedScenes] anyObject];
    if (!scene) return 0;
    CGRect bounds = [[scene coordinateSpace] bounds];
    UIWindow *window = [[UIWindow alloc] initWithWindowScene:scene];
    UIViewController *controller = [UIViewController new];
    BarChart *chart = [[BarChart alloc] initWithFrame:bounds];
    if (!window || !controller || !chart) {
        [chart release];
        [controller release];
        [window release];
        return 0;
    }
    [chart prepare:bounds];
    controller.view = chart;
    [chart release];
    window.rootViewController = controller;
    self.window = window;
    [window makeKeyAndVisible];
    [controller release];
    [window release];
    LOG("UIWindow makeKeyAndVisible returned");
    return 1;
}
- (void)applicationDidBecomeActive:(UIApplication *)app {
    LOG("UIApplicationDelegate didBecomeActive");
    int status = iuwp_present_windows();
    if (!status) LOG("UIWindow frame submitted");
    if (singleFrame || status) exit(status ? 3 : 0);
    dirty = 0;
    static CFRunLoopTimerRef input;
    if (!input) {
        CFRunLoopTimerContext context = {.info = self.window};
        input = CFRunLoopTimerCreate(0, CFAbsoluteTimeGetCurrent(), 1. / 30, 0, 0, pollInput, &context);
        if (!input) exit(4);
        CFRunLoopAddTimer(CFRunLoopGetMain(), input, kCFRunLoopDefaultMode);
        CFRelease(input); // The main run loop owns the timer.
    }
}
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        singleFrame = argc > 1 && !strcmp(argv[1], "--snapshot");
        untilTap = argc > 1 && !strcmp(argv[1], "--until-tap");
        checkForeground = argc > 1 && !strcmp(argv[argc - 1], "--check-foreground");
        LOG("UIKit main");
        NSString *delegate = NSStringFromClass([IUWPDelegate class]);
        if (!delegate) return 2;
        LOG("entering UIApplicationMain");
        Class principal = checkForeground ? objc_getClass("IUWPLocalApplication") : [LocalApplication class];
        if (!principal) return 7;
        return UIApplicationMain(argc, argv, NSStringFromClass(principal), delegate);
    }
}
