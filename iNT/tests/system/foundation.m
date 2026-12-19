// Compile Objective-C syntax directly. Only link-time declarations are local.
extern long write(int, const void *, unsigned long);
extern unsigned long strlen(const char *);
__attribute__((objc_root_class))
@interface NSObject
@end
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)s;
- (NSString *)uppercaseString;
- (const char *)UTF8String;
@end

int main(int argc, char **argv) {
    @autoreleasepool {
        NSString *text = [NSString stringWithUTF8String:argc > 1 ? argv[1] : "hello"];
        const char *upper = [[text uppercaseString] UTF8String];
        if (!upper) return 1;
        unsigned long n = strlen(upper);
        if (write(1, upper, n) != (long)n || write(1, "\n", 1) != 1) return 2;
    }
    return 0;
}
