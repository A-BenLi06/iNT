// Uses Darwin imports only. No raw SVC calls or host-side implementation.
typedef unsigned long size_t;
extern void *malloc(size_t);
extern void free(void *);
extern int snprintf(char *, size_t, const char *, ...);
extern int strcmp(const char *, const char *);
extern long write(int, const void *, size_t);
extern int getpid(void);
extern int pthread_main_np(void);
extern const char *getenv(const char *);

typedef void *Class;
typedef void *SEL;
typedef long (*Method)(void *, SEL, long);
extern Class objc_allocateClassPair(Class, const char *, size_t);
extern void objc_registerClassPair(Class);
extern Class objc_getClass(const char *);
extern Class object_getClass(void *);
extern const char *class_getName(Class);
extern SEL sel_registerName(const char *);
extern int class_addMethod(Class, SEL, Method, const char *);
extern void *class_createInstance(Class, size_t);
extern void *object_dispose(void *);
extern long objc_msgSend(void *, SEL, long);

static long twice(void *self, SEL selector, long x) {
    return self && selector ? x * 2 : -1;
}

static Class initialized;
static void initialize(Class self, SEL selector) {
    if (selector) initialized = self;
}

int main(int argc, char **argv) {
    if (getpid() <= 1 || !pthread_main_np()) return 1;
    const char *name = "IUWPProbe";
    Class type = objc_allocateClassPair(0, name, 0);
    SEL selector = sel_registerName("twice:");
    if (!type || !selector || !class_addMethod(type, selector, twice, "q@:q")) return 2;
    if (!class_addMethod(object_getClass(type), sel_registerName("initialize"),
                         (Method)initialize, "v@:")) return 8;
    objc_registerClassPair(type);
    if (objc_getClass(name) != type || strcmp(class_getName(type), name)) return 3;
    void *object = class_createInstance(type, 0);
    if (!object) return 4;
    long result = objc_msgSend(object, selector, 21);
    object_dispose(object);
    if (result != 42 || initialized != type) return 5;
    char *text = malloc(256);
    if (!text) return 6;
    const char *home = getenv("HOME");
    int n = snprintf(text, 256, "%s %ld %s %s\n", class_getName(type), result,
                     home ? home : "-", argc > 1 ? argv[1] : "-");
    int ok = n > 0 && n < 256 && write(1, text, n) == n;
    free(text);
    return ok ? 0 : 7;
}
