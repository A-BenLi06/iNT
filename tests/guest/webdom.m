// Exercise the system WebKitLegacy loader and DOM without the WKWebView JS bridge.
#import "../../third_party/ioswine/TapLamp/UIKitAPI.h"
extern void exit(int);
extern void *pthread_self(void);

@interface NSString : NSObject
+ (instancetype)stringWithContentsOfURL:(id)url encoding:(NSUInteger)encoding error:(id *)error;
- (BOOL)isEqualToString:(NSString *)s;
@end
@interface NSBundle : NSObject
+ (instancetype)mainBundle;
- (id)URLForResource:(NSString *)name withExtension:(NSString *)extension;
@end
@interface UIWebView : UIView
- (void)setDelegate:(id)delegate;
- (void)loadHTMLString:(NSString *)source baseURL:(id)url;
- (NSString *)stringByEvaluatingJavaScriptFromString:(NSString *)script;
@end

@interface WebAppDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation WebAppDelegate
@end
@interface ProbeSceneDelegate : UIResponder <UIWindowSceneDelegate>
@end
@implementation ProbeSceneDelegate
static UIWebView *page;
static void *mainThread;
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
      options:(UISceneConnectionOptions *)options {
    mainThread = pthread_self();
    page = [UIWebView new];
    [page setDelegate:self];
    id url = [[NSBundle mainBundle] URLForResource:@"index" withExtension:@"html"];
    if (!url) exit(4);
    NSString *html = [NSString stringWithContentsOfURL:url encoding:4 error:0];
    if (!html) exit(5);
    [page loadHTMLString:html baseURL:url];
}
- (void)webView:(UIWebView *)sender didFailLoadWithError:(id)error { exit(1); }
- (void)webViewDidFinishLoad:(UIWebView *)sender {
    if (sender != page || pthread_self() != mainThread) exit(2);
    NSString *text = [sender stringByEvaluatingJavaScriptFromString:
        @"document.querySelector('#terminal').textContent"];
    exit([text isEqualToString:@"ready 42"] ? 42 : 3);
}
@end

int main(int argc, char **argv) {
    @autoreleasepool { return UIApplicationMain(argc, argv, nil, @"WebAppDelegate"); }
}
