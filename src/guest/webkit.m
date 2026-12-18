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
- (void)dealloc;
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
@interface WKWebViewConfiguration : NSObject
- (id)userContentController;
@end
@interface WKWebView : NSObject
- (WKWebViewConfiguration *)configuration;
- (NSURL *)URL;
- (_Bool)isLoading;
- (NSString *)customUserAgent;
- (NSString *)_userAgent;
- (NSString *)_applicationNameForUserAgent;
@end
@interface WebView : NSObject
+ (NSString *)_standardUserAgentWithApplicationName:(NSString *)name;
@end

@interface NSArray : NSObject
+ (instancetype)array;
+ (instancetype)arrayWithObject:(id)value;
- (unsigned long)count;
- (id)objectAtIndex:(unsigned long)i;
@end
@interface NSMutableDictionary : NSObject
- (void)setObject:(id)value forKey:(id)key;
- (void)removeObjectForKey:(id)key;
- (id)objectForKey:(id)key;
- (NSArray *)allKeys;
@end
@interface NSObject (MessageHandler)
- (void)userContentController:(id)controller didReceiveScriptMessage:(id)message;
@end
@interface JSValue : NSObject
- (_Bool)isUndefined;
- (JSValue *)callWithArguments:(NSArray *)args;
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
// Capture intrinsics privately before any application script runs. Copy
// plain data, never pass arbitrary graphs or accessors to JSValue.toObject.
// Budget repeated references independently so a diamond cannot amplify.
static const char copyScript[] =
    "(() => {"
    "const {create, getPrototypeOf: proto, getOwnPropertyDescriptor: desc,"
    "       setPrototypeOf: setProto, prototype: plain} = Object;"
    "const isArray = Array.isArray;"
    "return root => {"
    "  let left = 1024, keys = 1024, chars = 65536;"
    "  const ancestors = create(null);"
    "  function copy(v, depth) {"
    "    if (--left < 0 || depth > 16) throw 0;"
    "    if (v === null || typeof v === 'boolean' || typeof v === 'number') return v;"
    "    if (typeof v === 'string' && (chars -= v.length) >= 0) return v;"
    "    if (typeof v !== 'object') throw 0;"
    "    for (let i = 0; i < depth; ++i) if (ancestors[i] === v) throw 0;"
    "    ancestors[depth] = v;"
    "    const array = isArray(v);"
    "    if (!array && proto(v) !== plain && proto(v) !== null) throw 0;"
    "    const out = array ? setProto([], null) : create(null);"
    "    const length = array ? desc(v, 'length').value : 0;"
    "    if (length > left) throw 0;"
    "    for (const key in v) {"
    "      if (--keys < 0 || (chars -= key.length) < 0) throw 0;"
    "      const d = desc(v, key);"
    "      if (!d || !d.enumerable) continue;"
    "      if (!desc(d, 'value')) throw 0;"
    "      if (array && key !== '' + out.length) throw 0;"
    "      out[key] = copy(d.value, depth + 1);"
    "    }"
    "    if (array && out.length !== length) throw 0;"
    "    return out;"
    "  }"
    "  try { return copy(root, 0); } catch (_) { return undefined; }"
    "};"
    "})()";

// Mirror the page-world registration API without replacing WebKit's own
// registry. Only the local blank-view context uses these associations.
static char handlersKey, messagesKey;
static void (*addHandler)(id, SEL, id, NSString *);
static void (*removeHandler)(id, SEL, NSString *);
static void (*removeAll)(id, SEL);

static void registered(id controller, SEL cmd, id handler, NSString *name) {
    addHandler(controller, cmd, handler, name);
    NSMutableDictionary *handlers = objc_getAssociatedObject(controller, &handlersKey);
    if (!handlers) {
        handlers = [objc_getClass("NSMutableDictionary") new];
        objc_setAssociatedObject(controller, &handlersKey, handlers, 1);
        [handlers release];
    }
    [handlers setObject:handler forKey:name];
}

static void removed(id controller, SEL cmd, NSString *name) {
    removeHandler(controller, cmd, name);
    [objc_getAssociatedObject(controller, &handlersKey) removeObjectForKey:name];
}

static void cleared(id controller, SEL cmd) {
    removeAll(controller, cmd);
    objc_setAssociatedObject(controller, &handlersKey, 0, 1);
}

// Script receives functions and plain data only. Copy at post time so
// subsequent mutations cannot change a queued message. Names are passed
// as values, never interpolated into source text.
static const char messageScript[] =
    "(copy => {"
    " const {create, defineProperty: define, freeze, setPrototypeOf: setProto} = Object;"
    " const handlers = create(null), api = create(null);"
    " let names = [], queue = setProto([], null), current;"
    " define(api, 'messageHandlers', {get: () => current});"
    " define(globalThis, 'window', {value: globalThis});"
    " define(globalThis, 'webkit', {value: api});"
    " return next => {"
    "   if (next === undefined) {"
    "     const old = queue; queue = setProto([], null); return old;"
    "   }"
    "   const active = create(null);"
    "   for (let i=0; i<next.length; ++i) {"
    "     const name = next[i];"
    "     if (!handlers[name]) handlers[name] = freeze({postMessage(value) {"
    "       if (handlers[name] !== this || queue.length >= 16) throw 0;"
    "       const body = copy(value);"
    "       if (body === undefined || queue.length >= 16) throw 0;"
    "       queue[queue.length] = setProto([name, body], null);"
    "     }});"
    "     active[name] = handlers[name];"
    "   }"
    "   for (let i=0; i<names.length; ++i) if (!active[names[i]]) delete handlers[names[i]];"
    "   names = next;"
    "   current = freeze(active);"
    " };"
    "})";

@interface IUWPLocalMessage : NSObject
@property(nonatomic, retain) WKWebView *webView;
@property(nonatomic, retain) NSString *name;
@property(nonatomic, retain) id body;
@end
@implementation IUWPLocalMessage
- (void)dealloc {
    [_webView release];
    [_name release];
    [_body release];
    [super dealloc];
}
@end

static void deliverMessages(WKWebView *view, id controller, JSValue *bridge) {
    NSArray *queue = [[bridge callWithArguments:0] toObject];
    for (unsigned long i = 0; i < [queue count]; ++i) {
        NSArray *pair = [queue objectAtIndex:i];
        NSString *name = [pair objectAtIndex:0];
        id handler = [objc_getAssociatedObject(controller, &handlersKey) objectForKey:name];
        if (!handler) continue;
        IUWPLocalMessage *message = [IUWPLocalMessage new];
        message.name = name;
        message.body = [pair objectAtIndex:1];
        message.webView = view;
        [handler userContentController:controller didReceiveScriptMessage:message];
        [message release];
    }
}

static char contextKey, copyKey;
static _Bool localScripts;
static void runLocal(WKWebView *view, NSString *source, Completion completion) {
    JSContext *context = objc_getAssociatedObject(view, &contextKey);
    if (!context) {
        context = [objc_getClass("JSContext") new];
        objc_setAssociatedObject(view, &contextKey, context, 1);
        JSValue *copier = [context evaluateScript:[NSString stringWithUTF8String:copyScript]];
        objc_setAssociatedObject(view, &copyKey, copier, 1);
        if (addHandler) {
            JSValue *factory = [context evaluateScript:[NSString stringWithUTF8String:messageScript]];
            JSValue *bridge = [factory callWithArguments:[objc_getClass("NSArray") arrayWithObject:copier]];
            objc_setAssociatedObject(view, &messagesKey, bridge, 1);
        }
        [context release];
    }
    [context setException:0];
    JSValue *bridge = objc_getAssociatedObject(view, &messagesKey);
    id controller = bridge ? [[view configuration] userContentController] : 0;
    if (bridge) {
        NSArray *names = [objc_getAssociatedObject(controller, &handlersKey) allKeys];
        if (!names) names = [objc_getClass("NSArray") array];
        [bridge callWithArguments:[objc_getClass("NSArray") arrayWithObject:names]];
    }
    JSValue *value = [context evaluateScript:source];
    _Bool threw = [context exception] != 0;
    [context setException:0];
    if (bridge) deliverMessages(view, controller, bridge);
    if (!completion) {
        [context setException:0];
        return;
    }
    enum { WKErrorWebContentProcessTerminated = 2, WKErrorJavaScriptExceptionOccurred = 4,
           WKErrorJavaScriptResultTypeIsUnsupported = 5 };
    long failure = 0;
    id result = 0;
    if (!context) failure = WKErrorWebContentProcessTerminated;
    else if (threw || [context exception]) failure = WKErrorJavaScriptExceptionOccurred;
    else if (value && ![value isUndefined]) {
        JSValue *copier = objc_getAssociatedObject(view, &copyKey);
        JSValue *safe = [copier callWithArguments:[objc_getClass("NSArray") arrayWithObject:value]];
        if ([context exception]) failure = WKErrorJavaScriptExceptionOccurred;
        else if (!safe || [safe isUndefined]) failure = WKErrorJavaScriptResultTypeIsUnsupported;
        else result = [safe toObject];
    }
    [context setException:0];
    NSError *error = failure ? [NSError errorWithDomain:[NSString stringWithUTF8String:"WKErrorDomain"]
                                                    code:failure userInfo:0] : 0;
    completion(result, error);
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
    if (localScripts) {
        Class controller = objc_getClass("WKUserContentController");
        void *add = class_getInstanceMethod(controller, @selector(addScriptMessageHandler:name:));
        void *remove = class_getInstanceMethod(controller, @selector(removeScriptMessageHandlerForName:));
        void *all = class_getInstanceMethod(controller, @selector(removeAllScriptMessageHandlers));
        if (add && remove) {
            addHandler = method_setImplementation(add, registered);
            removeHandler = method_setImplementation(remove, removed);
            if (all) removeAll = method_setImplementation(all, cleared);
        }
        TRACE("local JavaScriptCore");
    }
    evaluate = method_setImplementation(method, query);
    TRACE("installed");
}
