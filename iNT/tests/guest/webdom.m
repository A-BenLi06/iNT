// Exercise bundled HTML, external script loading and the page DOM through WKWebView.
#import "../../third_party/ioswine/TapLamp/UIKitAPI.h"
extern void exit(int);
extern int printf(const char *, ...);
extern int fflush(void *);
extern void *pthread_self(void);

@interface NSString : NSObject
- (BOOL)isEqualToString:(NSString *)s;
@end
@interface NSBundle : NSObject
+ (instancetype)mainBundle;
- (id)bundleURL;
- (id)URLForResource:(NSString *)name withExtension:(NSString *)extension;
@end
@interface NSObject (Script)
- (id)configuration;
- (id)userContentController;
- (void)addScriptMessageHandler:(id)handler name:(NSString *)name;
- (id)body;
- (id)webView;
@end
@interface WKWebView : UIView
- (void)setNavigationDelegate:(id)delegate;
- (id)loadFileURL:(id)url allowingReadAccessToURL:(id)root;
- (void)evaluateJavaScript:(NSString *)source completionHandler:(void (^)(id, id))completion;
- (BOOL)isLoading;
- (id)URL;
@end

@interface WebAppDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation WebAppDelegate
@end
@interface ProbeSceneDelegate : UIResponder <UIWindowSceneDelegate>
@property(nonatomic, strong) UIWindow *window;
@end
@implementation ProbeSceneDelegate
static WKWebView *page;
static id token, url;
static void *mainThread;
static int received, replaced;
- (void)userContentController:(id)controller didReceiveScriptMessage:(id)message {
    if ([message webView] != page || pthread_self() != mainThread) exit(7);
    if (!replaced) {
        if (![[message body] isEqualToString:@"next"]) exit(11);
        replaced = 1;
        token = [page loadFileURL:url allowingReadAccessToURL:[[NSBundle mainBundle] bundleURL]];
        if (!token) exit(12);
        return;
    }
    NSString *expected[] = {@"start", @"ready 42", @"tap", @"timer"};
    if (received >= 4 || ![[message body] isEqualToString:expected[received]]) exit(9);
    if (received == 2) printf("bundle tap\n");
    if (received == 3) printf("bundle timer\n");
    fflush(0);
    received++;
}
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
      options:(UISceneConnectionOptions *)options {
    mainThread = pthread_self();
    page = [WKWebView new];
    [page setNavigationDelegate:self];
    [[[page configuration] userContentController] addScriptMessageHandler:self name:@"terminal"];
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
    UIViewController *controller = [UIViewController new];
    controller.view = page;
    self.window.rootViewController = controller;
    [self.window makeKeyAndVisible];
    url = [[NSBundle mainBundle] URLForResource:@"index" withExtension:@"html"];
    if (!url) exit(4);
    if ([page loadFileURL:url allowingReadAccessToURL:url]) exit(5);
    id first = [[NSBundle mainBundle] URLForResource:@"first" withExtension:@"html"];
    token = [page loadFileURL:first allowingReadAccessToURL:[[NSBundle mainBundle] bundleURL]];
    if (!token || ![page isLoading]) exit(6);
}
- (void)webView:(WKWebView *)sender didFailNavigation:(id)navigation withError:(id)error { exit(1); }
- (void)webView:(WKWebView *)sender didFinishNavigation:(id)navigation {
    if (sender != page || pthread_self() != mainThread || navigation != token ||
        [page isLoading] || [page URL] != url) exit(2);
    if (received != 1) exit(10);
    [sender evaluateJavaScript:@"var text = document.querySelector('#terminal').textContent;"
                                "window.webkit.messageHandlers.terminal.postMessage(text); text"
             completionHandler:^(id text, id error) {
        if (error || ![text isEqualToString:@"ready 42"] || pthread_self() != mainThread) exit(3);
        if (received != 2) exit(8);
        printf("bundle DOM ready\n");
        fflush(0);
    }];
}
@end

int main(int argc, char **argv) {
    @autoreleasepool { return UIApplicationMain(argc, argv, nil, @"WebAppDelegate"); }
}
