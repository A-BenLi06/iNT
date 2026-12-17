#include "../../src/guest/runloop.h"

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
