// UIKit bitmap context, geometry, image capture and PNG encoder.
typedef unsigned long size_t;
typedef struct { double width, height; } CGSize;
typedef struct { double x, y, width, height; } CGRect;
extern long write(int, const void *, size_t);

__attribute__((objc_root_class))
@interface NSObject
+ (instancetype)alloc;
- (void)release;
@end
@interface UIColor : NSObject
+ (instancetype)colorWithRed:(double)r green:(double)g blue:(double)b alpha:(double)a;
- (void)setFill;
@end
struct Point { double x, y; };
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)text;
- (void)drawAtPoint:(struct Point)point withAttributes:(id)attributes;
@end
@interface UIBezierPath : NSObject
+ (instancetype)bezierPathWithOvalInRect:(CGRect)rect;
- (void)fill;
@end
@interface CALayer : NSObject
- (void)renderInContext:(void *)context;
- (void)setCornerRadius:(double)radius;
@end
@interface UIView : NSObject
- (instancetype)initWithFrame:(CGRect)frame;
- (void)setBackgroundColor:(UIColor *)color;
- (void)addSubview:(UIView *)other;
- (void)layoutIfNeeded;
- (CALayer *)layer;
@end
@interface UIImage : NSObject
- (CGSize)size;
- (double)scale;
@end
@interface NSData : NSObject
- (size_t)length;
- (const unsigned char *)bytes;
@end
extern void UIGraphicsBeginImageContextWithOptions(CGSize, _Bool, double);
extern void UIGraphicsEndImageContext(void);
extern void *UIGraphicsGetCurrentContext(void);
extern void UIRectFill(CGRect);
extern UIImage *UIGraphicsGetImageFromCurrentImageContext(void);
extern NSData *UIImagePNGRepresentation(UIImage *);

static int hierarchy(void *context) {
    UIView *view = [[UIView alloc] initWithFrame:(CGRect){0, 0, 64, 64}];
    UIView *child = [[UIView alloc] initWithFrame:(CGRect){8, 8, 32, 32}];
    if (!view || !child) return 6;
    [view setBackgroundColor:[UIColor colorWithRed:0 green:0 blue:1 alpha:1]];
    [child setBackgroundColor:[UIColor colorWithRed:1 green:0 blue:0 alpha:1]];
    [[child layer] setCornerRadius:6];
    [view addSubview:child];
    [child release];
    [view layoutIfNeeded];
    [[view layer] renderInContext:context];
    [view release];
    return 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        void *previous = UIGraphicsGetCurrentContext();
        UIGraphicsBeginImageContextWithOptions((CGSize){64, 64}, 0, 1);
        if (!UIGraphicsGetCurrentContext()) return 1;
        if (argc > 1 && argv[1][0] == 'v') {
            if (hierarchy(UIGraphicsGetCurrentContext())) return 6;
        } else if (argc > 1 && argv[1][0] == 't') {
            [[NSString stringWithUTF8String:"中"] drawAtPoint:(struct Point){4, 4} withAttributes:0];
            [[NSString stringWithUTF8String:"文"] drawAtPoint:(struct Point){4, 36} withAttributes:0];
        } else {
            [[UIColor colorWithRed:0 green:0 blue:1 alpha:1] setFill];
            UIRectFill((CGRect){0, 0, 64, 64});
            [[UIColor colorWithRed:1 green:0 blue:0 alpha:1] setFill];
            UIRectFill((CGRect){8, 8, 32, 32});
            [[UIColor colorWithRed:0 green:1 blue:0 alpha:1] setFill];
            [[UIBezierPath bezierPathWithOvalInRect:(CGRect){16, 16, 44, 44}] fill];
        }
        UIImage *image = UIGraphicsGetImageFromCurrentImageContext();
        UIGraphicsEndImageContext();
        if (UIGraphicsGetCurrentContext() != previous) return 2;
        if (!image || image.size.width != 64 || image.size.height != 64 || image.scale != 1) return 3;
        NSData *png = UIImagePNGRepresentation(image);
        if (!png || !png.bytes || !png.length) return 4;
        const unsigned char *bytes = png.bytes;
        size_t length = png.length;
        for (size_t sent = 0; sent < length;) {
            long n = write(1, bytes + sent, length - sent);
            if (n <= 0) return 5;
            sent += (size_t)n;
        }
    }
    return 0;
}
