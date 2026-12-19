// SPDX-License-Identifier: GPL-3.0-or-later
// Exercise the real UIKit background transition using ioswine's window.
#define main control_main
#include "../../third_party/ioswine/ControlProbe/main.m"
#undef main

extern id const UIApplicationDidEnterBackgroundNotification;
@interface NSNotificationCenter : NSObject
+ (instancetype)defaultCenter;
- (void)addObserver:(id)observer selector:(SEL)selector name:(id)name object:(id)object;
@end
@interface NSUserDefaults : NSObject
- (instancetype)initWithSuiteName:(NSString *)name;
- (void)setObject:(id)value forKey:(NSString *)key;
@end

@interface NSObject (Type)
+ (Class)class;
@end
@interface GroupWriter : NSObject
@end
@implementation GroupWriter
+ (void)background:(id)sender {
    NSUserDefaults *suite = [[NSUserDefaults alloc] initWithSuiteName:@"group.app.ish.iSH"];
    [suite setObject:@"after-close" forKey:@"iUWPGroupTest"];
}
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        [[NSNotificationCenter defaultCenter] addObserver:[GroupWriter class] selector:@selector(background:)
            name:UIApplicationDidEnterBackgroundNotification object:nil];
        return control_main(argc, argv);
    }
}
