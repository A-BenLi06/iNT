// Exercise WebKit's public API from a guest with a real UIKit main queue.
#import "../../third_party/ioswine/TapLamp/UIKitAPI.h"

extern void exit(int);
extern void *pthread_self(void);

@interface NSString : NSObject
- (BOOL)isEqualToString:(NSString *)string;
- (unsigned long)length;
@end
@class NSError;
@interface WKWebView : UIView
@property(nonatomic, copy) NSString *customUserAgent;
- (void)evaluateJavaScript:(NSString *)source completionHandler:(void (^)(id, NSError *))callback;
@end

static WKWebView *view;
static int phase;
static void *mainThread;

@interface WebAppDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation WebAppDelegate
@end
@interface ProbeSceneDelegate : UIResponder <UIWindowSceneDelegate>
@end
@implementation ProbeSceneDelegate
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
      options:(UISceneConnectionOptions *)options {
    mainThread = pthread_self();
    view = [WKWebView new];
    [view evaluateJavaScript:@"navigator.userAgent" completionHandler:^(id value, NSError *error) {
        if (phase != 1 || pthread_self() != mainThread) exit(1);
        if (error || ![value length] || [value isEqualToString:@"TestBrowser/1"]) exit(2);
        phase = 2;
        view.customUserAgent = @"TestBrowser/1";
        [view evaluateJavaScript:@"navigator.userAgent" completionHandler:^(id custom, NSError *failure) {
            if (phase != 3 || pthread_self() != mainThread) exit(3);
            if (failure || ![custom isEqualToString:@"TestBrowser/1"]) exit(4);
            exit(42);
        }];
        phase = 3;
    }];
    phase = 1;
}
@end

int main(int argc, char **argv) {
    @autoreleasepool { return UIApplicationMain(argc, argv, nil, @"WebAppDelegate"); }
}
