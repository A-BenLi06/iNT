// SPDX-License-Identifier: GPL-3.0-or-later
#include "../../src/guest/present.h"
#include "../../src/guest/runloop.h"

extern char *getenv(const char *);
extern int strcmp(const char *, const char *);
__attribute__((objc_root_class))
@interface NSObject
@end
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)value;
- (const char *)UTF8String;
@end
@interface NSURL : NSObject
- (NSString *)path;
- (NSURL *)URLByAppendingPathComponent:(NSString *)name;
@end
@interface NSFileManager : NSObject
+ (instancetype)defaultManager;
- (NSURL *)containerURLForSecurityApplicationGroupIdentifier:(NSString *)identifier;
@end
@interface NSData : NSObject
+ (instancetype)dataWithContentsOfURL:(NSURL *)url;
+ (instancetype)dataWithBytes:(const void *)bytes length:(unsigned long)count;
- (_Bool)writeToURL:(NSURL *)url atomically:(_Bool)atomic;
- (unsigned long)length;
- (const char *)bytes;
@end

@interface NSDictionary : NSObject
+ (instancetype)dictionaryWithContentsOfFile:(NSString *)path;
- (NSString *)objectForKey:(NSString *)key;
@end
@interface NSUserDefaults : NSObject
+ (instancetype)alloc;
+ (instancetype)standardUserDefaults;
- (instancetype)initWithSuiteName:(NSString *)name;
- (id)objectForKey:(NSString *)key;
- (void)setObject:(id)value forKey:(NSString *)key;
- (_Bool)synchronize;
@end

static NSString *text(const char *s) { return [NSString stringWithUTF8String:s]; }

int main(void) {
    @autoreleasepool {
        NSFileManager *manager = [NSFileManager defaultManager];
        NSString *identifier = text("group.app.ish.iSH");
        NSURL *url = [manager containerURLForSecurityApplicationGroupIdentifier:identifier];
        char *mode = getenv("GROUP_TEST");
        if (!mode) return 10;
        if (*mode == 'n') {
            if (url) return 11;
        } else {
            if (!url || strcmp([[url path] UTF8String], "/Data/Library/SharedResources/AppGroups/group.app.ish.iSH"))
                return 12;
            if ([manager containerURLForSecurityApplicationGroupIdentifier:text("group.other")] ||
                [manager containerURLForSecurityApplicationGroupIdentifier:text("group.app.ish.iSH/../other")])
                return 13;
            NSUserDefaults *defaults = [[NSUserDefaults alloc] initWithSuiteName:identifier];
            if (!defaults) return 16;
            NSString *key = text("iUWPGroupTest");
            NSString *beforeValue = [defaults objectForKey:key];
            if (*mode == 'r') {
                if (!beforeValue || strcmp([beforeValue UTF8String], "A")) return 17;
            } else {
                if (beforeValue) return 18;
                [defaults setObject:text(mode) forKey:key];
                if (![defaults synchronize]) return 19;
                NSString *value = [defaults objectForKey:key];
                if (!value || strcmp([value UTF8String], mode)) return 20;
                NSString *path = text("/Data/Library/Preferences/group.app.ish.iSH.plist");
                for (unsigned i = 0; ; ++i) {
                    NSString *saved = [[NSDictionary dictionaryWithContentsOfFile:path] objectForKey:key];
                    if (saved && !strcmp([saved UTF8String], mode)) break;
                    if (i == 40) return 21;
                    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.2, 0);
                }
            }
            if ([[NSUserDefaults standardUserDefaults] objectForKey:key]) return 22;
            NSURL *file = [url URLByAppendingPathComponent:text("probe.txt")];
            NSData *before = [NSData dataWithContentsOfURL:file];
            if (*mode == 'r') {
                if ([before length] != 1 || *[before bytes] != 'A') return 14;
            } else if (before || ![[NSData dataWithBytes:mode length:1] writeToURL:file atomically:0]) return 15;
        }
        unsigned pixel = 0xff112233;
        return iuwp_submit_frame(&pixel, 1, 1, 4);
    }
}
