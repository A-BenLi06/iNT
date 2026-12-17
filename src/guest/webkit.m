// SPDX-License-Identifier: GPL-3.0-or-later
// Like ioswine's guest/webkit/webkit_bridge.m, install the bridge in the
// guest. Leave navigation and script execution with the system WebKit.
extern Class objc_getClass(const char *);
extern void *class_getInstanceMethod(Class, SEL);
extern void *method_setImplementation(void *, void *);
extern long write(int, const void *, unsigned long);
extern char _dispatch_main_q;
extern void dispatch_async(void *, void (^)(void));

__attribute__((objc_root_class))
@interface NSObject { Class isa; }
+ (_Bool)respondsToSelector:(SEL)selector;
- (_Bool)respondsToSelector:(SEL)selector;
@end
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)bytes;
- (_Bool)isEqualToString:(NSString *)other;
- (unsigned long)length;
@end
@interface NSURL : NSObject
- (NSString *)absoluteString;
@end
@interface NSError : NSObject
+ (instancetype)errorWithDomain:(NSString *)domain code:(long)code userInfo:(id)info;
@end
@interface WKWebView : NSObject
- (NSURL *)URL;
- (_Bool)isLoading;
- (NSString *)customUserAgent;
- (NSString *)_userAgent;
- (NSString *)_applicationNameForUserAgent;
@end
@interface WebView : NSObject
+ (NSString *)_standardUserAgentWithApplicationName:(NSString *)name;
@end

typedef void (^Completion)(id, id);
static void (*evaluate)(WKWebView *, SEL, NSString *, Completion);
static _Bool trace;
#define TRACE(s) do { if (trace) write(2, "iUWPUIKit WebKit " s "\n", sizeof("iUWPUIKit WebKit " s)); } while (0)

static void query(WKWebView *view, SEL cmd, NSString *script, Completion completion) {
    // There is no WebContent service here. Ask WebKit's UI process for
    // the configured value before trying the system WebCore default.
    if (completion && [script isEqualToString:[NSString stringWithUTF8String:"navigator.userAgent"]]) {
        NSURL *url = [view URL];
        if ([view isLoading] || (url && ![[url absoluteString] isEqualToString:
                                         [NSString stringWithUTF8String:"about:blank"]])) {
            evaluate(view, cmd, script, completion);
            return;
        }
        NSString *agent = [view customUserAgent];
        if (!agent && [view respondsToSelector:@selector(_userAgent)]) agent = [view _userAgent];
        if (![agent length]) {
            // WebKitLegacy exposes WebCore's standard user-agent generator.
            // Use it only when already loaded, without linking another framework.
            Class web = objc_getClass("WebView");
            if ([web respondsToSelector:@selector(_standardUserAgentWithApplicationName:)] &&
                [view respondsToSelector:@selector(_applicationNameForUserAgent)])
                agent = [web _standardUserAgentWithApplicationName:[view _applicationNameForUserAgent]];
        }
        if ([agent length]) {
            TRACE("user agent");
            dispatch_async(&_dispatch_main_q, ^{ completion(agent, 0); });
            return;
        }
        // On some releases the page has no default agent until navigation.
        // Finish the pending request just as a missing WebContent process
        // would. Let the app choose its fallback instead of inventing a UA.
        enum { WKErrorWebContentProcessTerminated = 2 };
        NSError *error = [NSError errorWithDomain:[NSString stringWithUTF8String:"WKErrorDomain"]
                                            code:WKErrorWebContentProcessTerminated userInfo:0];
        TRACE("no WebContent");
        dispatch_async(&_dispatch_main_q, ^{ completion(0, error); });
        return;
    }
    evaluate(view, cmd, script, completion);
}

void iuwp_install_webkit(_Bool tracing) {
    if (evaluate) return;
    Class cls = objc_getClass("WKWebView");
    if (!cls) return;
    void *method = class_getInstanceMethod(cls, @selector(evaluateJavaScript:completionHandler:));
    if (!method) return;
    trace = tracing;
    evaluate = method_setImplementation(method, query);
    TRACE("installed");
}
