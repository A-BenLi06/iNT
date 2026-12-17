// Like ioswine's UIKitCTS sfsymbols page, query UIKit itself for a known
// symbol and a missing name. Use the default configuration at this display.
typedef struct { double width, height; } CGSize;
extern long write(int, const void *, unsigned long);

__attribute__((objc_root_class))
@interface NSObject
@end
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)text;
@end
@interface UIImage : NSObject
+ (instancetype)systemImageNamed:(NSString *)name;
- (_Bool)isSymbolImage;
- (CGSize)size;
- (double)scale;
@end

int main(void) {
    @autoreleasepool {
        UIImage *heart = [UIImage systemImageNamed:[NSString stringWithUTF8String:"heart"]];
        if (!heart) return 1;
        if (![heart isSymbolImage]) return 2;
        CGSize size = [heart size];
        if (!(size.width > 0 && size.width < 256 && size.height > 0 && size.height < 256)) return 3;
        if (!([heart scale] > 0)) return 4;
        if ([UIImage systemImageNamed:[NSString stringWithUTF8String:"definitely.not.a.symbol"]]) return 5;
        static const char ok[] = "system symbol ok\n";
        return write(1, ok, sizeof ok - 1) == sizeof ok - 1 ? 0 : 6;
    }
}
