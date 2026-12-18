// Exercise WebKit's public API from a guest with a real UIKit main queue.
#include "calls.h"
#import "../../third_party/ioswine/TapLamp/UIKitAPI.h"

extern void exit(int);
extern void *pthread_self(void);

@interface NSString : NSObject
- (BOOL)isEqualToString:(NSString *)string;
- (unsigned long)length;
@end
@interface NSArray : NSObject
- (id)objectAtIndex:(unsigned long)index;
- (unsigned long)count;
@end
@interface NSDictionary : NSObject
- (id)objectForKey:(NSString *)key;
@end
@interface NSNumber : NSObject
- (int)intValue;
@end
@interface NSError : NSObject
- (long)code;
- (NSString *)domain;
@end
@interface WKUserContentController : NSObject
- (void)addScriptMessageHandler:(id)handler name:(NSString *)name;
- (void)removeScriptMessageHandlerForName:(NSString *)name;
@end
@interface WKWebViewConfiguration : NSObject
- (WKUserContentController *)userContentController;
@end
@interface WKWebView : UIView
- (WKWebViewConfiguration *)configuration;
@property(nonatomic, copy) NSString *customUserAgent;
- (void)evaluateJavaScript:(NSString *)source completionHandler:(void (^)(id, NSError *))callback;
@end

static WKWebView *view;
static int phase;
static void *mainThread;

@interface WKScriptMessage : NSObject
- (NSString *)name;
- (id)body;
- (WKWebView *)webView;
@end
static int received;
@interface MessageReceiver : UIResponder
@end
@implementation MessageReceiver
- (void)userContentController:(WKUserContentController *)controller didReceiveScriptMessage:(WKScriptMessage *)msg {
    if (pthread_self() != mainThread || controller != [[view configuration] userContentController] ||
        [msg webView] != view || ![[msg name] isEqualToString:@"propUpdate"]) exit(22);
    if (++received > 18) exit(23);
    NSArray *args = [msg body];
    if ([args count] != 2 || ![[args objectAtIndex:0] isEqualToString:@"cursor"] ||
        [[args objectAtIndex:1] intValue] != received) exit(24);
}
@end

static void checkMessages(void) {
    WKUserContentController *controller = [[view configuration] userContentController];
    [controller addScriptMessageHandler:[MessageReceiver new] name:@"propUpdate"];
    [view evaluateJavaScript:@"var channel = window.webkit.messageHandlers.propUpdate;"
                              "var args = ['cursor',1];channel.postMessage(args);args[1]=2;"
                              "webkit.messageHandlers['propUpdate'].postMessage(args);args[1]=3;"
                              "try { channel.postMessage(a) } catch (_) {}" completionHandler:nil];
    [view evaluateJavaScript:@"typeof webkit.messageHandlers.unknown" completionHandler:^(id type, NSError *error) {
        if (error || received != 2 || ![type isEqualToString:@"undefined"]) exit(25);
        WKWebView *second = [WKWebView new];
        [second evaluateJavaScript:@"typeof webkit.messageHandlers.propUpdate" completionHandler:^(id type, NSError *error) {
            if (error || ![type isEqualToString:@"undefined"]) exit(27);
            [view evaluateJavaScript:@"for (let n=3; n<=19; ++n) channel.postMessage(['cursor',n])"
                    completionHandler:^(id value, NSError *overflow) {
                if (value || [overflow code] != 4 || received != 18) exit(28);
                [controller removeScriptMessageHandlerForName:@"propUpdate"];
                [view evaluateJavaScript:@"try { channel.postMessage(args) } catch (_) {}"
                                          "typeof webkit.messageHandlers.propUpdate"
                        completionHandler:^(id removed, NSError *failure) {
                    if (failure || received != 18 || ![removed isEqualToString:@"undefined"]) exit(26);
                    exit(42);
                }];
            }];
        }];
    }];
}

static void checkResult(unsigned step) {
    NSString *cases[] = {
        @"var a={}; a.self=a; a",
        @"Array(1000000)",
        @"Array.from({length:20}).reduce(a=>[a],0)",
        @"'x'.repeat(65537)",
        @"var touched = false; ({ get key(){ touched=true; return 42; }})",
        @"Array(31).fill(Array(34).fill(1))",
        @"Object.getOwnPropertyDescriptor = () => { throw 0 }; Array.isArray = () => false; "
         "var shared = {score:subtotal}; ({rows:[shared, shared], ok:!touched})"
    };
    unsigned count = sizeof cases / sizeof cases[0];
    [view evaluateJavaScript:cases[step] completionHandler:^(id result, NSError *error) {
        if (pthread_self() != mainThread) exit(12);
        if (step + 1 < count) {
            if (result || [error code] != 5) exit(13 + step);
            checkResult(step + 1);
            return;
        }
        if (error || ![[result objectForKey:@"ok"] intValue]) exit(21);
        NSArray *rows = [result objectForKey:@"rows"];
        if ([rows count] != 2) exit(19);
        for (unsigned i = 0; i < 2; ++i)
            if ([[[rows objectAtIndex:i] objectForKey:@"score"] intValue] != 10) exit(20);
        checkMessages();
    }];
}

@interface WebAppDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation WebAppDelegate
@end
@interface ProbeSceneDelegate : UIResponder <UIWindowSceneDelegate>
@end
@implementation ProbeSceneDelegate
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
      options:(UISceneConnectionOptions *)options {
    // JSC and bundled libraries can read the counters directly.
    word t0 = call(-3, 0, 0, 0, 0, 0, 0), physical, virtualCount, frequency;
    __asm__ volatile("mrs %0, cntpct_el0\n mrs %1, cntvct_el0\n mrs %2, cntfrq_el0\n mrs xzr, cntpct_el0\n mrs xzr, cntvct_el0"
                     : "=r"(physical), "=r"(virtualCount), "=r"(frequency));
    word t1 = call(-4, 0, 0, 0, 0, 0, 0);
    if (frequency != 24000000) exit(9);
    if (physical < t0 || virtualCount < physical || virtualCount > t1) exit(10);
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
            phase = 4;
            [view evaluateJavaScript:@"var subtotal = [2,3,5].reduce((a,b)=>a+b)" completionHandler:nil];
            [view evaluateJavaScript:@"String(subtotal * 4 + 2)" completionHandler:^(id number, NSError *err) {
                if (phase != 5 || pthread_self() != mainThread) exit(5);
                if (err || ![number isEqualToString:@"42"]) exit(6);
                [view evaluateJavaScript:@"throw new Error('oops')" completionHandler:^(id result, NSError *exception) {
                    if (result || [exception code] != 4 || ![[exception domain] isEqualToString:@"WKErrorDomain"]) exit(7);
                    [view evaluateJavaScript:@"typeof subtotal" completionHandler:^(id type, NSError *err) {
                        if (err || ![type isEqualToString:@"number"]) exit(8);
                        WKWebView *other = [WKWebView new];
                        [other evaluateJavaScript:@"typeof subtotal" completionHandler:^(id type, NSError *err) {
                            if (err || ![type isEqualToString:@"undefined"]) exit(11);
                            checkResult(0);
                        }];
                    }];
                }];
            }];
            phase = 5;
        }];
        phase = 3;
    }];
    phase = 1;
}
@end

int main(int argc, char **argv) {
    @autoreleasepool { return UIApplicationMain(argc, argv, nil, @"WebAppDelegate"); }
}
