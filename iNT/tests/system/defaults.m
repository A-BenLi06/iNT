// Declarations only. Each process uses Foundation's standard application domain.
#include "../../src/guest/runloop.h"
extern int strcmp(const char *, const char *);
__attribute__((objc_root_class))
@interface NSObject
- (_Bool)isEqual:(id)other;
@end
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)bytes;
+ (instancetype)stringWithFormat:(NSString *)format, ...;
@end
extern NSString *NSHomeDirectory(void);
@interface NSBundle : NSObject
+ (instancetype)mainBundle;
- (NSString *)bundleIdentifier;
@end
@interface NSDictionary : NSObject
+ (instancetype)dictionaryWithContentsOfFile:(NSString *)path;
- (id)objectForKey:(NSString *)key;
@end
@interface NSUserDefaults : NSObject
+ (instancetype)standardUserDefaults;
- (id)objectForKey:(NSString *)key;
- (void)setObject:(id)value forKey:(NSString *)key;
- (void)removeObjectForKey:(NSString *)key;
- (_Bool)synchronize;
@end

// Updates to an existing domain can be coalesced on a dispatch timer,
// even after synchronize returns. Allow a bounded number of run-loop
// turns and verify the on-disk value independently of the defaults cache.
static int saved(NSString *key, NSString *expected) {
    NSString *format = [NSString stringWithUTF8String:"%@/Library/Preferences/%@.plist"];
    NSString *path = [NSString stringWithFormat:format, NSHomeDirectory(), [[NSBundle mainBundle] bundleIdentifier]];
    for (int i = 0; i < 80; ++i) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.2, 0);
        NSDictionary *domain = [NSDictionary dictionaryWithContentsOfFile:path];
        if (!domain) continue;
        id value = [domain objectForKey:key];
        if (expected ? [expected isEqual:value] : !value) return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 2 && argc != 3) return 1;
    @autoreleasepool {
        NSUserDefaults *defaults = [NSUserDefaults standardUserDefaults];
        NSString *key = [NSString stringWithUTF8String:"阅读位置"];
        NSString *expected = argc == 3 ? [NSString stringWithUTF8String:argv[2]] : 0;
        if (!defaults || !key || (argc == 3 && !expected)) return 2;
        if (!strcmp(argv[1], "set") && expected) {
            [defaults setObject:expected forKey:key];
            if (![expected isEqual:[defaults objectForKey:key]]) return 3;
            if (![defaults synchronize]) return 4;
        } else if (!strcmp(argv[1], "remove") && !expected) {
            if (![defaults objectForKey:key]) return 5;
            [defaults removeObjectForKey:key];
            if ([defaults objectForKey:key]) return 6;
            if (![defaults synchronize]) return 7;
        } else if (strcmp(argv[1], "expect")) return 1;
        if (strcmp(argv[1], "expect") && !saved(key, expected)) return 11;
        id actual = [defaults objectForKey:key];
        if (expected && ![expected isEqual:actual]) return 8;
        if (!expected && actual) return 9;
        static const char ok[] = "defaults ok\n";
        return write(1, ok, sizeof ok - 1) == sizeof ok - 1 ? 0 : 10;
    }
}
