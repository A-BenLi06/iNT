// A normal scene-based UIKit app. Only UIScrollView moves the content after launch.
#import "../../third_party/ioswine/TapLamp/UIKitAPI.h"

typedef struct { double x, y; } CGPoint;
typedef struct { double width, height; } CGSize;
typedef struct { CGPoint origin; CGSize size; } CGRect;

@interface UIView (Geometry)
@property(nonatomic) CGRect frame;
- (void)addSubview:(UIView *)view;
@end
@interface UIScrollView : UIView
@property(nonatomic) CGSize contentSize;
@property(nonatomic) CGPoint contentOffset;
@property(nonatomic) BOOL pagingEnabled;
@property(nonatomic, weak) id delegate;
@end
extern int printf(const char *, ...);
extern int fflush(void *);

@interface ScrollController : UIViewController
@end
@implementation ScrollController
- (void)loadView {
    UIScrollView *scroll = [UIScrollView new];
    scroll.frame = (CGRect){{0, 0}, {360, 480}};
    scroll.contentSize = (CGSize){1080, 480};
    scroll.pagingEnabled = 1;
    for (int i = 0; i < 3; ++i) {
        UIView *page = [UIView new];
        page.frame = (CGRect){{360 * i, 0}, {360, 480}};
        page.backgroundColor = i == 0 ? [UIColor blueColor] : i == 1 ? [UIColor greenColor] : [UIColor whiteColor];
        [scroll addSubview:page];
    }
    scroll.contentOffset = (CGPoint){720, 0};
    scroll.delegate = self;
    self.view = [UIView new];
    [self.view addSubview:scroll];
}
- (void)scrollViewWillBeginDragging:(UIScrollView *)scroll {
    printf("drag %.0f\n", scroll.contentOffset.x);
    fflush(0);
}
- (void)scrollViewDidEndDecelerating:(UIScrollView *)scroll {
    printf("settled %.0f\n", scroll.contentOffset.x);
    fflush(0);
}
@end

@interface ScrollAppDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation ScrollAppDelegate
@end
@interface ProbeSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow *window;
@end
@implementation ProbeSceneDelegate
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
      options:(UISceneConnectionOptions *)options {
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
    self.window.rootViewController = [ScrollController new];
    [self.window makeKeyAndVisible];
}
@end

int main(int argc, char **argv) {
    @autoreleasepool { return UIApplicationMain(argc, argv, nil, @"ScrollAppDelegate"); }
}
