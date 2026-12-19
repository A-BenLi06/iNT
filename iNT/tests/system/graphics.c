// iOS ARM64 ABI declarations for a bitmap-only CoreGraphics client.
typedef unsigned long size_t;
typedef struct { double x, y, width, height; } CGRect;
extern void *CGColorSpaceCreateDeviceRGB(void);
extern void CGColorSpaceRelease(void *);
extern void *CGBitmapContextCreate(void *, size_t, size_t, size_t, size_t, void *, unsigned);
extern void CGContextSetRGBFillColor(void *, double, double, double, double);
extern void CGContextFillRect(void *, CGRect);
extern void CGContextFillEllipseInRect(void *, CGRect);
extern void CGContextRelease(void *);
extern long write(int, const void *, size_t);

enum {
    side = 128, inset = 16, diameter = side - 2 * inset,
    kCGImageAlphaPremultipliedFirst = 2, kCGBitmapByteOrder32Little = 2 << 12
};
_Alignas(16) static unsigned pixels[side][side];
_Static_assert(sizeof(unsigned) == 4, "BGRA8 pixel size");

int main(void) {
    void *space = CGColorSpaceCreateDeviceRGB();
    if (!space) return 1;
    void *context = CGBitmapContextCreate(pixels, side, side, 8, sizeof pixels[0], space,
                                        kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    CGColorSpaceRelease(space);
    if (!context) return 2;
    CGContextSetRGBFillColor(context, 0, 0, 1, 1);
    CGContextFillRect(context, (CGRect){0, 0, side, side});
    CGContextSetRGBFillColor(context, 1, 0, 0, 1);
    CGContextFillEllipseInRect(context, (CGRect){inset, inset, diameter, diameter});
    CGContextRelease(context);

    const unsigned blue = 0xff0000ff, red = 0xffff0000;
    if (pixels[0][0] != blue || pixels[0][side - 1] != blue ||
        pixels[side - 1][0] != blue || pixels[side - 1][side - 1] != blue ||
        pixels[side / 2][side / 2] != red) return 3;
    const unsigned char *bytes = (const unsigned char *)&pixels;
    for (size_t sent = 0; sent < sizeof pixels;) {
        long n = write(1, bytes + sent, sizeof pixels - sent);
        if (n <= 0) return 4;
        sent += (size_t)n;
    }
    return 0;
}
