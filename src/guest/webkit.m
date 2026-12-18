// SPDX-License-Identifier: GPL-3.0-or-later
// Like ioswine's guest/webkit/webkit_bridge.m, install the bridge in the
// guest. Leave navigation and loaded pages with the system WebKit.
extern char *getenv(const char *);
extern id objc_getAssociatedObject(id, const void *);
extern void objc_setAssociatedObject(id, const void *, id, unsigned long);
extern Class objc_getClass(const char *);
extern void *class_getInstanceMethod(Class, SEL);
extern void *method_setImplementation(void *, void *);
extern long write(int, const void *, unsigned long);
extern char _dispatch_main_q;
extern void dispatch_async(void *, void (^)(void));

__attribute__((objc_root_class))
@interface NSObject { Class isa; }
+ (instancetype)new;
- (void)release;
- (id)copy;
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

@interface JSValue : NSObject
- (_Bool)isUndefined;
- (_Bool)isNull;
- (_Bool)isString;
- (_Bool)isNumber;
- (_Bool)isBoolean;
- (id)toObject;
@end
@interface JSContext : NSObject
- (JSValue *)evaluateScript:(NSString *)script;
- (JSValue *)exception;
- (void)setException:(JSValue *)error;
@end

typedef void (^Completion)(id, id);
static void (*evaluate)(WKWebView *, SEL, NSString *, Completion);
static _Bool trace;
#define TRACE(s) do { if (trace) write(2, "iUWPUIKit WebKit " s "\n", sizeof("iUWPUIKit WebKit " s)); } while (0)

// Explicit opt-in for trusted local applications only. A guest JSContext
// has no DOM, networking or process isolation. Neither the context nor
// native JSValue wrappers may cross the WKWebView completion boundary.
static char contextKey;
static _Bool localScripts;
static void runLocal(WKWebView *view, NSString *source, Completion completion) {
    JSContext *context = objc_getAssociatedObject(view, &contextKey);
    if (!context) {
        context = [objc_getClass("JSContext") new];
        objc_setAssociatedObject(view, &contextKey, context, 1);
        [context release];
    }
    [context setException:0];
    JSValue *value = [context evaluateScript:source];
    enum { WKErrorWebContentProcessTerminated = 2, WKErrorJavaScriptExceptionOccurred = 4,
           WKErrorJavaScriptResultTypeIsUnsupported = 5 };
    long failure = 0;
    id result = 0;
    if (!context) failure = WKErrorWebContentProcessTerminated;
    else if ([context exception]) failure = WKErrorJavaScriptExceptionOccurred;
    else if ([value isNull] || [value isString] || [value isNumber] || [value isBoolean])
        result = [value toObject];
    else if (![value isUndefined]) failure = WKErrorJavaScriptResultTypeIsUnsupported;
    [context setException:0];
    NSError *error = failure ? [NSError errorWithDomain:[NSString stringWithUTF8String:"WKErrorDomain"]
                                                    code:failure userInfo:0] : 0;
    if (completion) completion(result, error);
}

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
    if (localScripts && script && ![view URL] && ![view isLoading]) {
        NSString *source = [script copy];
        dispatch_async(&_dispatch_main_q, ^{ runLocal(view, source, completion); });
        [source release];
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
    const char *setting = getenv("IUWP_WEBKIT_LOCAL_JS");
    localScripts = setting && setting[0] == '1' && !setting[1] && objc_getClass("JSContext");
    if (localScripts) TRACE("local JavaScriptCore");
    evaluate = method_setImplementation(method, query);
    TRACE("installed");
}
