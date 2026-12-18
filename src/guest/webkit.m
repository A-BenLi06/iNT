// SPDX-License-Identifier: GPL-3.0-or-later
// Like ioswine's guest/webkit/webkit_bridge.m, install the bridge in the
// guest. Bundle navigation via WebKitLegacy requires a separate opt-in.
extern int snprintf(char *, unsigned long, const char *, ...);
extern int access(const char *, int);
extern char *getenv(const char *);
extern id objc_loadWeak(id *);
extern id objc_storeWeak(id *, id);
extern void objc_destroyWeak(id *);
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
- (id)autorelease;
- (id)retain;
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
+ (instancetype)stringWithContentsOfURL:(id)url encoding:(unsigned long)encoding error:(id *)error;
- (NSString *)stringByStandardizingPath;
- (NSString *)stringByAppendingString:(NSString *)suffix;
- (_Bool)hasPrefix:(NSString *)prefix;
- (NSString *)pathExtension;
@end
@interface NSURL : NSObject
- (NSString *)absoluteString;
- (_Bool)isFileURL;
- (NSString *)host;
- (NSString *)path;
@end
@interface NSBundle : NSObject
+ (instancetype)mainBundle;
- (NSString *)bundlePath;
@end
@interface NSError : NSObject
+ (instancetype)errorWithDomain:(NSString *)domain code:(long)code userInfo:(id)info;
@end
@interface WKWebViewConfiguration : NSObject
- (id)userContentController;
@end
typedef struct { double x, y, width, height; } WebRect;
typedef struct { double x, y; } WebPoint;
@interface NSObject (WebGeometry)
- (WebRect)bounds;
- (id)superview;
- (WebPoint)convertPoint:(WebPoint)point fromView:(id)view;
@end
@interface UIWebView : NSObject
- (WebRect)bounds;
- (void)setDelegate:(id)delegate;
- (void)setFrame:(WebRect)frame;
- (void)setAutoresizingMask:(unsigned long)mask;
- (NSString *)stringByEvaluatingJavaScriptFromString:(NSString *)script;
- (void)loadHTMLString:(NSString *)source baseURL:(NSURL *)url;
- (void)removeFromSuperview;
- (id)valueForKeyPath:(NSString *)path;
@end
@interface WKWebView : NSObject
- (WebRect)bounds;
- (void)addSubview:(id)page;
- (id)navigationDelegate;
- (id)loadFileURL:(NSURL *)file allowingReadAccessToURL:(NSURL *)root;
- (WKWebViewConfiguration *)configuration;
- (NSURL *)URL;
- (_Bool)isLoading;
- (NSString *)customUserAgent;
- (NSString *)_userAgent;
- (NSString *)_applicationNameForUserAgent;
@end
@interface WebView : NSObject
+ (NSString *)_standardUserAgentWithApplicationName:(NSString *)name;
- (id)mainFrame;
- (id)frameLoadDelegate;
@end
@interface NSObject (FrameContext)
- (id)javaScriptContext;
- (void)webView:(id)view didClearWindowObject:(id)window forFrame:(id)frame;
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

// Explicit opt-in for trusted local applications only. Neither the context nor
// native JSValue wrappers may cross the WKWebView completion boundary.
// Blank views capture intrinsics before app scripts. Bundle pages can
// already have run trusted scripts by the time the load completes. Copy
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
// registry. Only opt-in local contexts use these associations.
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
    " let names = [], queue = setProto([], null), current, wake;"
    " define(api, 'messageHandlers', {get: () => current});"
    " if (!globalThis.window) define(globalThis, 'window', {value: globalThis});"
    " define(globalThis, 'webkit', {value: api});"
    " return next => {"
    "   if (typeof next === 'function') { wake = next; return; }"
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
    "       if (wake && queue.length === 1) wake();"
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

static _Bool deliverMessages(WKWebView *view, id controller, JSValue *bridge) {
    NSArray *queue = [[bridge callWithArguments:0] toObject];
    for (unsigned long i = 0; i < [queue count]; ++i) {
        // A handler can synchronously start a new navigation.
        if (objc_getAssociatedObject(view, &messagesKey) != bridge) break;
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
    return [queue count] != 0;
}

static char contextKey, copyKey;
static _Bool localScripts;
static void bindContext(id view, JSContext *context) {
    objc_setAssociatedObject(view, &contextKey, context, 1);
    if (context) {
        JSValue *copier = [context evaluateScript:[NSString stringWithUTF8String:copyScript]];
        objc_setAssociatedObject(view, &copyKey, copier, 1);
        if (addHandler) {
            JSValue *factory = [context evaluateScript:[NSString stringWithUTF8String:messageScript]];
            JSValue *bridge = [factory callWithArguments:[objc_getClass("NSArray") arrayWithObject:copier]];
            objc_setAssociatedObject(view, &messagesKey, bridge, 1);
        }
    } else {
        objc_setAssociatedObject(view, &copyKey, 0, 1);
        objc_setAssociatedObject(view, &messagesKey, 0, 1);
    }
}

static NSArray *handlerNames(id controller) {
    NSArray *names = [objc_getAssociatedObject(controller, &handlersKey) allKeys];
    return names ? names : [objc_getClass("NSArray") array];
}

static id syncHandlers(WKWebView *view, JSValue *bridge) {
    id controller = bridge ? [[view configuration] userContentController] : 0;
    if (bridge) [bridge callWithArguments:[objc_getClass("NSArray") arrayWithObject:handlerNames(controller)]];
    return controller;
}

static void runLocal(WKWebView *view, NSString *source, Completion completion) {
    JSContext *context = objc_getAssociatedObject(view, &contextKey);
    if (!context) {
        context = [objc_getClass("JSContext") new];
        bindContext(view, context);
        [context release];
    }
    [context setException:0];
    JSValue *bridge = objc_getAssociatedObject(view, &messagesKey);
    id controller = syncHandlers(view, bridge);
    JSValue *value = [context evaluateScript:source];
    _Bool threw = [context exception] != 0;
    [context setException:0];
    if (bridge) deliverMessages(view, controller, bridge);
    if (context != objc_getAssociatedObject(view, &contextKey)) {
        if (completion) completion(0, [NSError errorWithDomain:
            [NSString stringWithUTF8String:"WKErrorDomain"] code:2 userInfo:0]);
        return;
    }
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

// UIWebView shares the app's process and file permissions. Only accept
// trusted packaged pages whose caller already grants the whole bundle.
// This is not an implementation of WebContent's per-resource sandbox.
static char pageKey;
static NSURL *(*originalURL)(WKWebView *, SEL);
static _Bool (*originalLoading)(WKWebView *, SEL);
@interface NSObject (Navigation)
- (void)webView:(WKWebView *)view didFinishNavigation:(id)navigation;
- (void)webView:(WKWebView *)view didFailNavigation:(id)navigation withError:(NSError *)error;
@end
// The JavaScript callback keeps only this signal alive. Access owner on
// the main queue and detach it before the page is replaced or released.
@interface IUWPPageSignal : NSObject { id _weakOwner; }
@property(nonatomic, assign) WKWebView *owner;
@property(nonatomic, retain) NSArray *names;
@property(atomic, retain) id pending;
@end
@implementation IUWPPageSignal
- (WKWebView *)owner { return objc_loadWeak(&_weakOwner); }
- (void)setOwner:(WKWebView *)view { objc_storeWeak(&_weakOwner, view); }
- (void)dealloc {
    objc_destroyWeak(&_weakOwner);
    [_pending release];
    [_names release];
    [super dealloc];
}
@end

@interface IUWPBundlePage : NSObject
@property(nonatomic, retain) IUWPPageSignal *signal;
@property(nonatomic, assign) WKWebView *owner;
@property(nonatomic, retain) UIWebView *page;
@property(nonatomic, retain) NSURL *url;
@property(nonatomic, retain) id token;
@property(nonatomic) _Bool loading;
@end

@interface NSObject (WebPainting)
- (id)layer;
- (NSArray *)sublayers;
- (void)setNeedsDisplay;
@end
// The desktop capture path renders the current CALayer backing stores.
// WebCore can leave cached tiles unchanged after a synchronous DOM edit.
static void invalidatePage(id layer, unsigned depth) {
    if (depth >= 128) return;
    [layer setNeedsDisplay];
    NSArray *children = [layer sublayers];
    for (unsigned long i = 0; i < [children count]; ++i)
        invalidatePage([children objectAtIndex:i], depth + 1);
}

static char signalKey;
enum { retainAtomic = 01401 }; // OBJC_ASSOCIATION_RETAIN
static void (*clearWindow)(id, SEL, WebView *, id, id);

// Transfer JavaScriptCore objects from WebKit's frame callback to UIKit.
// Never ask a WebKit worker to call an application's message delegate.
static void drainPage(IUWPPageSignal *signal) {
    WKWebView *view = signal.owner;
    IUWPBundlePage *page = view ? objc_getAssociatedObject(view, &pageKey) : 0;
    id pending = signal.pending;
    if (pending) signal.pending = 0;
    if (!page || page.signal != signal) return;
    if (pending) {
        char *keys[] = {&contextKey, &copyKey, &messagesKey};
        for (unsigned i = 0; i < 3; ++i)
            objc_setAssociatedObject(view, keys[i], objc_getAssociatedObject(pending, keys[i]), 1);
    }
    JSValue *bridge = objc_getAssociatedObject(view, &messagesKey);
    if (bridge && deliverMessages(view, [[view configuration] userContentController], bridge) &&
        signal.owner && !page.loading) {
        TRACE("bundle async message");
        invalidatePage([page.page layer], 0);
    }
}

static void wakeOnPost(JSValue *bridge, IUWPPageSignal *signal) {
    if (!bridge) return;
    id notify = [[^{
        dispatch_async(&_dispatch_main_q, ^{ drainPage(signal); });
    } copy] autorelease];
    [bridge callWithArguments:[objc_getClass("NSArray") arrayWithObject:notify]];
}

static void pageWindow(id delegate, SEL cmd, WebView *web, id window, id frame) {
    clearWindow(delegate, cmd, web, window, frame);
    IUWPPageSignal *signal = objc_getAssociatedObject(web, &signalKey);
    if (!signal || frame != [web mainFrame] || ![frame respondsToSelector:@selector(javaScriptContext)]) return;
    JSContext *context = [frame javaScriptContext];
    if (!context) return;
    objc_setAssociatedObject(web, &signalKey, 0, retainAtomic);
    id pending = [[objc_getClass("NSObject") new] autorelease];
    bindContext(pending, context);
    JSValue *bridge = objc_getAssociatedObject(pending, &messagesKey);
    [bridge callWithArguments:[objc_getClass("NSArray") arrayWithObject:signal.names]];
    wakeOnPost(bridge, signal);
    signal.pending = pending;
    // Release the transient context -> block -> signal -> pending cycle
    // even if navigation was cancelled while the frame was starting.
    dispatch_async(&_dispatch_main_q, ^{ drainPage(signal); });
    TRACE("bundle document start");
}

static void preparePage(IUWPBundlePage *page) {
    IUWPPageSignal *signal = [[IUWPPageSignal new] autorelease];
    signal.owner = page.owner;
    signal.names = handlerNames([[page.owner configuration] userContentController]);
    page.signal = signal;
    // Use the system's existing frame delegate. Pages outside this bridge
    // have no association and continue through the original callback.
    @try {
        WebView *web = [page.page valueForKeyPath:[NSString stringWithUTF8String:"documentView.webView"]];
        Class cls = objc_getClass("UIWebViewWebViewDelegate");
        SEL selector = @selector(webView:didClearWindowObject:forFrame:);
        void *method = class_getInstanceMethod(cls, selector);
        if (!method || ![[web frameLoadDelegate] respondsToSelector:selector]) return;
        if (!clearWindow) clearWindow = method_setImplementation(method, pageWindow);
        objc_setAssociatedObject(web, &signalKey, signal, retainAtomic);
    } @catch (...) {
        TRACE("bundle document start unavailable");
    }
}

@implementation IUWPBundlePage
- (_Bool)tapInWindow:(id)window x:(double)px y:(double)py {
    if (_loading || !objc_getAssociatedObject(_owner, &contextKey)) return 0;
    WebRect frame = [window bounds], bounds = [_page bounds];
    WebPoint windowPoint = {frame.x + frame.width * px, frame.y + frame.height * py};
    WebPoint point = [_page convertPoint:windowPoint fromView:window];
    double x = (point.x - bounds.x) / bounds.width;
    double y = (point.y - bounds.y) / bounds.height;
    if (!(x >= 0 && y >= 0 && x < 1 && y < 1)) return 0;
    // WebCore uses CSS pixels. Normalize to its viewport, not the Windows
    // desktop scale. Pass only bounded integers into the script.
    char script[192];
    snprintf(script, sizeof script,
        "document.elementFromPoint(innerWidth*%u/1000000,innerHeight*%u/1000000)?.click();document.body.offsetHeight",
        (unsigned)(x * 1000000), (unsigned)(y * 1000000));
    TRACE("bundle tap");
    JSValue *bridge = objc_getAssociatedObject(_owner, &messagesKey);
    id controller = syncHandlers(_owner, bridge);
    [_page stringByEvaluatingJavaScriptFromString:[NSString stringWithUTF8String:script]];
    invalidatePage([_page layer], 0);
    if (bridge) deliverMessages(_owner, controller, bridge);
    return 1;
}
- (void)dealloc {
    _signal.owner = 0;
    _signal.pending = 0;
    [_signal release];
    [_page setDelegate:0];
    [_page release];
    [_url release];
    [_token release];
    [super dealloc];
}
- (void)webView:(UIWebView *)sender didFailLoadWithError:(NSError *)error {
    if (!_loading || sender != _page) return;
    _loading = 0;
    _signal.owner = 0;
    _signal.pending = 0;
    id delegate = [_owner navigationDelegate];
    if ([delegate respondsToSelector:@selector(webView:didFailNavigation:withError:)])
        [delegate webView:_owner didFailNavigation:_token withError:error];
}
- (void)webViewDidFinishLoad:(UIWebView *)sender {
    if (!_loading || sender != _page) return;
    JSContext *context = 0;
    @try {
        context = [sender valueForKeyPath:[NSString stringWithUTF8String:
            "documentView.webView.mainFrame.javaScriptContext"]];
    } @catch (...) {
        TRACE("WebKitLegacy context unavailable");
    }
    if (![context respondsToSelector:@selector(evaluateScript:)]) {
        [self webView:sender didFailLoadWithError:[NSError errorWithDomain:
            [NSString stringWithUTF8String:"WKErrorDomain"] code:2 userInfo:0]];
        return;
    }
    // A document-start message can replace this page inside its callback.
    [[self retain] autorelease];
    drainPage(_signal);
    if (!_signal.owner) return;
    if (!objc_getAssociatedObject(_owner, &contextKey)) {
        bindContext(_owner, context);
        wakeOnPost(objc_getAssociatedObject(_owner, &messagesKey), _signal);
    }
    syncHandlers(_owner, objc_getAssociatedObject(_owner, &messagesKey));
    _loading = 0;
    TRACE("bundle DOM ready");
    id delegate = [_owner navigationDelegate];
    if ([delegate respondsToSelector:@selector(webView:didFinishNavigation:)])
        [delegate webView:_owner didFinishNavigation:_token];
}
@end

// Reuse ioswine's UIKit hit test. Only a stationary contact inside a
// bridged page is translated; drags stay with the native scroll view.
_Bool iuwp_web_tap(void *window, void *hit, double x, double y) {
    if (!originalURL) return 0;
    for (id view = (id)hit; view; view = [view superview]) {
        IUWPBundlePage *state = objc_getAssociatedObject(view, &pageKey);
        if (state) return [state tapInWindow:(id)window x:x y:y];
    }
    return 0;
}

static NSURL *pageURL(WKWebView *view, SEL cmd) {
    IUWPBundlePage *state = objc_getAssociatedObject(view, &pageKey);
    return state ? state.url : originalURL(view, cmd);
}

static _Bool pageLoading(WKWebView *view, SEL cmd) {
    IUWPBundlePage *state = objc_getAssociatedObject(view, &pageKey);
    return state ? state.loading : originalLoading(view, cmd);
}

static id loadBundle(WKWebView *view, SEL cmd, NSURL *url, NSURL *root) {
    (void)cmd;
    if (![url isFileURL] || ![root isFileURL] || [[url host] length] || [[root host] length]) return 0;
    NSString *bundle = [[[NSBundle mainBundle] bundlePath] stringByStandardizingPath];
    NSString *path = [[url path] stringByStandardizingPath];
    if (![bundle length] || ![[[root path] stringByStandardizingPath] isEqualToString:bundle] ||
        ![path hasPrefix:[bundle stringByAppendingString:[NSString stringWithUTF8String:"/"]]] ||
        ![[path pathExtension] isEqualToString:[NSString stringWithUTF8String:"html"]]) return 0;
    NSString *html = [NSString stringWithContentsOfURL:url encoding:4 error:0];
    if (!html) return 0;
    UIWebView *page = [[objc_getClass("UIWebView") new] autorelease];
    if (!page) return 0;
    IUWPBundlePage *old = objc_getAssociatedObject(view, &pageKey);
    old.signal.owner = 0;
    old.signal.pending = 0;
    [old.page setDelegate:0];
    [old.page removeFromSuperview];
    bindContext(view, 0);
    IUWPBundlePage *state = [[IUWPBundlePage new] autorelease];
    state.owner = view;
    state.url = url;
    state.token = [[objc_getClass("NSObject") new] autorelease];
    state.loading = 1;
    state.page = page;
    objc_setAssociatedObject(view, &pageKey, state, 1);
    [state.page setDelegate:state];
    [state.page setFrame:[view bounds]];
    [state.page setAutoresizingMask:2 | 16]; // flexible width and height
    [view addSubview:state.page];
    preparePage(state);
    [state.page loadHTMLString:html baseURL:url];
    return state.token;
}

static void query(WKWebView *view, SEL cmd, NSString *script, Completion completion) {
    IUWPBundlePage *state = objc_getAssociatedObject(view, &pageKey);
    if (state && script) {
        NSString *source = [script copy];
        dispatch_async(&_dispatch_main_q, ^{
            if (state == objc_getAssociatedObject(view, &pageKey) &&
                !state.loading && objc_getAssociatedObject(view, &contextKey)) {
                runLocal(view, source, completion);
                if (state == objc_getAssociatedObject(view, &pageKey)) invalidatePage([state.page layer], 0);
            } else if (completion) {
                completion(0, [NSError errorWithDomain:[NSString stringWithUTF8String:"WKErrorDomain"]
                                                  code:2 userInfo:0]);
            }
        });
        [source release];
        return;
    }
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
        dispatch_async(&_dispatch_main_q, ^{
            if (!objc_getAssociatedObject(view, &pageKey)) runLocal(view, source, completion);
            else if (completion) completion(0, [NSError errorWithDomain:
                [NSString stringWithUTF8String:"WKErrorDomain"] code:2 userInfo:0]);
        });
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
    const char *dom = getenv("IUWP_WEBKIT_BUNDLE_DOM");
    if (dom && dom[0] == '1' && !dom[1] && objc_getClass("UIWebView") && objc_getClass("JSContext") &&
        !access("/System/Library/PrivateFrameworks/WebCore.framework/Info.plist", 4)) {
        void *load = class_getInstanceMethod(cls, @selector(loadFileURL:allowingReadAccessToURL:));
        void *url = class_getInstanceMethod(cls, @selector(URL));
        void *loading = class_getInstanceMethod(cls, @selector(isLoading));
        if (load && url && loading) {
            originalURL = method_setImplementation(url, pageURL);
            originalLoading = method_setImplementation(loading, pageLoading);
            method_setImplementation(load, loadBundle);
            TRACE("bundle navigation");
        }
    }
    if (localScripts || originalURL) {
        Class controller = objc_getClass("WKUserContentController");
        void *add = class_getInstanceMethod(controller, @selector(addScriptMessageHandler:name:));
        void *remove = class_getInstanceMethod(controller, @selector(removeScriptMessageHandlerForName:));
        void *all = class_getInstanceMethod(controller, @selector(removeAllScriptMessageHandlers));
        if (add && remove) {
            addHandler = method_setImplementation(add, registered);
            removeHandler = method_setImplementation(remove, removed);
            if (all) removeAll = method_setImplementation(all, cleared);
        }
        if (localScripts) TRACE("local JavaScriptCore");
    }
    evaluate = method_setImplementation(method, query);
    TRACE("installed");
}
