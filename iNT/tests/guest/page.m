// Interactive horizontal pages. UIKit alone manages the transition after launch.
#import "../../third_party/ioswine/TapLamp/UIKitAPI.h"

extern int printf(const char *, ...);
extern int fflush(void *);
enum { UIPageViewControllerTransitionStyleScroll = 1, UIPageViewControllerNavigationOrientationHorizontal = 0 };
@interface NSArray : NSObject
+ (instancetype)arrayWithObject:(id)object;
- (id)firstObject;
@end
@interface UIPageViewController : UIViewController
- (instancetype)initWithTransitionStyle:(long)style navigationOrientation:(long)orientation options:(id)options;
@property(nonatomic, weak) id delegate;
@property(nonatomic, weak) id dataSource;
@property(nonatomic, readonly) NSArray *viewControllers;
- (void)setViewControllers:(NSArray *)pages direction:(long)direction animated:(BOOL)animated completion:(id)block;
@end

@interface PageAppDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation PageAppDelegate
@end
@interface ProbeSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow *window;
@property(nonatomic, strong) UIViewController *white;
@property(nonatomic, strong) UIViewController *green;
@property(nonatomic, strong) UIViewController *blue;
@end
@implementation ProbeSceneDelegate
- (UIViewController *)page:(UIColor *)color {
    UIViewController *page = [UIViewController new];
    page.view = [UIView new];
    page.view.backgroundColor = color;
    return page;
}
- (const char *)name:(UIViewController *)page {
    return page == self.white ? "white" : page == self.green ? "green" : page == self.blue ? "blue" : "unknown";
}
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
      options:(UISceneConnectionOptions *)options {
    self.white = [self page:[UIColor whiteColor]];
    self.green = [self page:[UIColor greenColor]];
    self.blue = [self page:[UIColor blueColor]];
    UIPageViewController *pages = [[UIPageViewController alloc]
        initWithTransitionStyle:UIPageViewControllerTransitionStyleScroll
        navigationOrientation:UIPageViewControllerNavigationOrientationHorizontal options:nil];
    pages.dataSource = self;
    pages.delegate = self;
    [pages setViewControllers:[NSArray arrayWithObject:self.white] direction:0 animated:NO completion:nil];
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
    self.window.rootViewController = pages;
    [self.window makeKeyAndVisible];
}
- (UIViewController *)pageViewController:(UIPageViewController *)pages
      viewControllerBeforeViewController:(UIViewController *)page {
    return page == self.white ? self.green : page == self.green ? self.blue : nil;
}
- (UIViewController *)pageViewController:(UIPageViewController *)pages
       viewControllerAfterViewController:(UIViewController *)page {
    return page == self.blue ? self.green : page == self.green ? self.white : nil;
}
- (void)pageViewController:(UIPageViewController *)pages willTransitionToViewControllers:(NSArray *)pending {
    printf("willTransition %s\n", [self name:pending.firstObject]);
    fflush(0);
}
- (void)pageViewController:(UIPageViewController *)pages didFinishAnimating:(BOOL)finished
   previousViewControllers:(NSArray *)previous transitionCompleted:(BOOL)completed {
    printf("didFinishAnimating finished=%d completed=%d from=%s visible=%s\n",
           finished, completed, [self name:previous.firstObject], [self name:pages.viewControllers.firstObject]);
    fflush(0);
}
@end

int main(int argc, char **argv) {
    @autoreleasepool { return UIApplicationMain(argc, argv, nil, @"PageAppDelegate"); }
}
