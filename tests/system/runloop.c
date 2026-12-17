// ARM64 declarations for the public CoreFoundation run loop APIs.
typedef struct __CFRunLoop *CFRunLoopRef;
typedef struct __CFRunLoopTimer *CFRunLoopTimerRef;
typedef const struct __CFString *CFStringRef;
typedef const struct __CFAllocator *CFAllocatorRef;
typedef struct {
    long version;
    void *info;
    const void *(*retain)(const void *);
    void (*release)(const void *);
    CFStringRef (*copyDescription)(const void *);
} CFRunLoopTimerContext;
extern const CFStringRef kCFRunLoopDefaultMode;
extern double CFAbsoluteTimeGetCurrent(void);
extern CFRunLoopRef CFRunLoopGetCurrent(void);
extern CFRunLoopRef CFRunLoopGetMain(void);
extern CFRunLoopTimerRef CFRunLoopTimerCreate(CFAllocatorRef, double, double, unsigned long, long,
                                             void (*)(CFRunLoopTimerRef, void *), CFRunLoopTimerContext *);
extern void CFRunLoopAddTimer(CFRunLoopRef, CFRunLoopTimerRef, CFStringRef);
extern int CFRunLoopRunInMode(CFStringRef, double, unsigned char);
extern void CFRunLoopStop(CFRunLoopRef);
extern unsigned char CFRunLoopTimerIsValid(CFRunLoopTimerRef);
extern void CFRunLoopTimerInvalidate(CFRunLoopTimerRef);
extern void CFRelease(const void *);
extern long write(int, const void *, unsigned long);

struct Probe {
    CFRunLoopRef loop;
    CFRunLoopTimerRef timer;
    double fired;
    unsigned calls;
};

static void fire(CFRunLoopTimerRef timer, void *context) {
    struct Probe *probe = context;
    if (timer == probe->timer && CFRunLoopGetCurrent() == probe->loop)
        probe->fired = CFAbsoluteTimeGetCurrent();
    ++probe->calls;
    CFRunLoopStop(probe->loop);
}

int main(void) {
    enum { kCFRunLoopRunStopped = 2 };
    struct Probe probe = {.loop = CFRunLoopGetCurrent()};
    if (!probe.loop || probe.loop != CFRunLoopGetMain()) return 1;
    CFRunLoopTimerContext context = {.info = &probe};
    double deadline = CFAbsoluteTimeGetCurrent() + 0.25;
    probe.timer = CFRunLoopTimerCreate(0, deadline, 0, 0, 0, fire, &context);
    if (!probe.timer || !CFRunLoopTimerIsValid(probe.timer)) return 2;
    CFRunLoopAddTimer(probe.loop, probe.timer, kCFRunLoopDefaultMode);
    int reason = CFRunLoopRunInMode(kCFRunLoopDefaultMode, 2.0, 0);
    CFRunLoopTimerInvalidate(probe.timer);
    int valid = CFRunLoopTimerIsValid(probe.timer);
    CFRelease(probe.timer);
    if (reason != kCFRunLoopRunStopped) return 3;
    if (probe.calls != 1 || probe.fired < deadline) return 4;
    if (valid) return 5;
    static const char ok[] = "runloop ok\n";
    return write(1, ok, sizeof ok - 1) == sizeof ok - 1 ? 0 : 6;
}
