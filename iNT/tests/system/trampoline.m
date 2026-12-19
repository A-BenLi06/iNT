// Exercise the actual libobjc block trampoline without loading Foundation.
typedef long (*Method)(id, SEL, long);
extern Method imp_implementationWithBlock(id);
extern id imp_getBlock(Method);
extern _Bool imp_removeBlock(Method);
extern Class objc_getClass(const char *);
extern SEL sel_registerName(const char *);
extern long write(int, const void *, unsigned long);

// The caller must be able to use the copied block after this frame has gone.
__attribute__((noinline))
static Method makeMethod(const void *expected, long increment) {
    return imp_implementationWithBlock(^long(id self, long value) {
        return (const void *)self == expected ? value + increment : -1;
    });
}

int main(int argc, char **argv) {
    (void)argv;
    Class receiver = objc_getClass("NSObject");
    SEL selector = sel_registerName("addIncrement:");
    if (!receiver || !selector) return 1;
    Method method = makeMethod(receiver, 20 + argc);
    if (!method) return 2;
    if (!imp_getBlock(method)) return 3;
    long result = method(receiver, selector, 22 - argc);
    if (!imp_removeBlock(method)) return 4;
    if (result != 42) return 5;
    static const char output[] = "trampoline 42\n";
    return write(1, output, sizeof output - 1) == sizeof output - 1 ? 0 : 6;
}
