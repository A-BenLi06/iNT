extern long write(int, const void *, unsigned long);
extern unsigned long strlen(const char *);
__attribute__((objc_root_class))
@interface NSObject
@end
@interface NSString : NSObject
- (const char *)UTF8String;
@end
@interface NSBundle : NSObject
+ (instancetype)mainBundle;
- (NSString *)bundleIdentifier;
- (NSString *)bundlePath;
@end

static int line(NSString *string) {
    const char *value = [string UTF8String];
    if (!value) value = "(nil)";
    unsigned long size = strlen(value);
    return write(1, value, size) == (long)size && write(1, "\n", 1) == 1;
}

int main(void) {
    @autoreleasepool {
        NSBundle *bundle = [NSBundle mainBundle];
        NSString *identifier = [bundle bundleIdentifier];
        if (!line(identifier)) return 1;
        NSString *path = [bundle bundlePath];
        if (!line(path)) return 2;
        return !bundle ? 3 : !identifier ? 4 : !path ? 5 : 0;
    }
}
