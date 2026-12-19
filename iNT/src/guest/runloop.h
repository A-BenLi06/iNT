#pragma once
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
extern const CFStringRef kCFRunLoopCommonModes;
extern double CFAbsoluteTimeGetCurrent(void);
extern CFRunLoopRef CFRunLoopGetCurrent(void);
extern CFRunLoopRef CFRunLoopGetMain(void);
extern CFRunLoopTimerRef CFRunLoopTimerCreate(CFAllocatorRef, double, double, unsigned long, long,
                                             void (*)(CFRunLoopTimerRef, void *), CFRunLoopTimerContext *);
extern void CFRunLoopAddTimer(CFRunLoopRef, CFRunLoopTimerRef, CFStringRef);
extern void CFRunLoopRemoveTimer(CFRunLoopRef, CFRunLoopTimerRef, CFStringRef);
extern int CFRunLoopRunInMode(CFStringRef, double, unsigned char);
extern void CFRunLoopStop(CFRunLoopRef);
extern unsigned char CFRunLoopTimerIsValid(CFRunLoopTimerRef);
extern void CFRunLoopTimerInvalidate(CFRunLoopTimerRef);
extern void CFRelease(const void *);
extern long write(int, const void *, unsigned long);
