// Declarations only. The implementation comes from the installed iOS shared cache.
typedef unsigned long size_t;
typedef struct { double x, y, width, height; } CGRect;
extern long write(int, const void *, size_t);
#define LOG(s) ((void)write(1, s "\n", sizeof(s)))

__attribute__((objc_root_class))
@interface NSObject
+ (instancetype)alloc;
+ (instancetype)new;
+ (Class)class;
- (void)release;
@end
@interface NSString : NSObject
@end
extern NSString *NSStringFromClass(Class);
@class UIApplication, NSDictionary;
@interface UIScreen : NSObject
+ (instancetype)mainScreen;
- (CGRect)bounds;
@end
@interface UIColor : NSObject
+ (instancetype)colorWithRed:(double)r green:(double)g blue:(double)b alpha:(double)a;
@end
@interface UIView : NSObject
@property(nonatomic, retain) UIColor *backgroundColor;
@end
@interface UIViewController : NSObject
@property(nonatomic, retain) UIView *view;
@end
@interface UIWindow : UIView
- (instancetype)initWithFrame:(CGRect)frame;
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
    UIWindow *window = [[UIWindow alloc] initWithFrame:[[UIScreen mainScreen] bounds]];
    UIViewController *controller = [UIViewController new];
    if (!window || !controller || !controller.view) {
        [controller release];
        [window release];
        return 0;
    }
    controller.view.backgroundColor = [UIColor colorWithRed:0.1 green:0.5 blue:0.9 alpha:1];
    window.rootViewController = controller;
    self.window = window;
    [window makeKeyAndVisible];
    [controller release];
    [window release];
    LOG("UIWindow makeKeyAndVisible returned");
    return 1;
}
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        LOG("UIKit main");
        NSString *delegate = NSStringFromClass([IUWPDelegate class]);
        if (!delegate) return 2;
        LOG("entering UIApplicationMain");
        return UIApplicationMain(argc, argv, 0, delegate);
    }
}
