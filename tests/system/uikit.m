// Declarations only. The implementation comes from the installed iOS shared cache.
#include "pattern.h"
typedef unsigned long size_t;
extern long write(int, const void *, size_t);
extern int iuwp_present_windows(void);
extern int strcmp(const char *, const char *);
extern void exit(int);
static _Bool singleFrame;
#define LOG(s) ((void)write(1, s "\n", sizeof(s)))

@interface NSString : NSObject
@end
extern NSString *NSStringFromClass(Class);
@class NSDictionary;
@interface NSSet : NSObject
- (id)anyObject;
@end
@interface UIApplication : NSObject
- (NSSet *)connectedScenes;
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
    UIWindowScene *scene = [[app connectedScenes] anyObject];
    if (!scene) return 0;
    CGRect bounds = [[scene coordinateSpace] bounds];
    UIWindow *window = [[UIWindow alloc] initWithWindowScene:scene];
    UIViewController *controller = [UIViewController new];
    if (!window || !controller || !controller.view) {
        [controller release];
        [window release];
        return 0;
    }
    pattern(controller.view, bounds);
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
    if (singleFrame) exit(status ? 3 : 0);
}
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        singleFrame = argc > 1 && !strcmp(argv[1], "--snapshot");
        LOG("UIKit main");
        NSString *delegate = NSStringFromClass([IUWPDelegate class]);
        if (!delegate) return 2;
        LOG("entering UIApplicationMain");
        return UIApplicationMain(argc, argv, NSStringFromClass([LocalApplication class]), delegate);
    }
}
