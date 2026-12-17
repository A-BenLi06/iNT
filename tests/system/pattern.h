#pragma once
typedef struct { double x, y, width, height; } CGRect;

// Match the real root object's layout so synthesized subclass ivars start
// after the class pointer. Offset zero is reserved for isa.
__attribute__((objc_root_class))
@interface NSObject {
    Class isa;
}
+ (instancetype)alloc;
+ (instancetype)new;
+ (Class)class;
- (void)release;
@end
@interface UIColor : NSObject
+ (instancetype)colorWithRed:(double)r green:(double)g blue:(double)b alpha:(double)a;
@end
@interface CALayer : NSObject
- (void)setCornerRadius:(double)value;
@end
@interface UIView : NSObject
@property(nonatomic, retain) UIColor *backgroundColor;
- (instancetype)initWithFrame:(CGRect)frame;
- (void)addSubview:(UIView *)view;
- (CALayer *)layer;
@end

static const double heights[] = {.18, .34, .52, .26, .42, .32, .14};
enum { barCount = sizeof heights / sizeof *heights };

static UIColor *barColor(int i) {
    return [UIColor colorWithRed:.23 + .09*i green:.86 - .07*i blue:1 alpha:1];
}

static void pattern(UIView *canvas, CGRect bounds, UIView **bars) {
    // A scalable geometry fixture. The guest builds and lays out every view.
    canvas.backgroundColor = [UIColor colorWithRed:0.06 green:0.1 blue:0.2 alpha:1];
    double side = bounds.width < bounds.height ? bounds.width : bounds.height;
    double x = bounds.width * .5, y = bounds.height * .5;
    for (int i = 0; i < barCount; ++i) {
        double h = side * heights[i];
        double center = x + (i - (barCount - 1) / 2.) * .1 * side;
        CGRect frame = {center - .03 * side, y - h * .5, .06 * side, h};
        UIView *shape = [[UIView alloc] initWithFrame:frame];
        shape.backgroundColor = barColor(i);
        [[shape layer] setCornerRadius:.03 * side];
        [canvas addSubview:shape];
        if (bars) bars[i] = shape;
        [shape release];
    }
}
