// Use the system Foundation classes on each side of a process restart.
extern int strcmp(const char *, const char *);
extern long write(int, const void *, unsigned long);
__attribute__((objc_root_class))
@interface NSObject
@end
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)bytes;
- (NSString *)stringByAppendingPathComponent:(NSString *)component;
@end
extern NSString *NSHomeDirectory(void);
@interface NSFileManager : NSObject
+ (instancetype)defaultManager;
- (_Bool)createDirectoryAtPath:(NSString *)path withIntermediateDirectories:(_Bool)create
                    attributes:(id)attributes error:(id *)error;
@end
@interface NSData : NSObject
+ (instancetype)dataWithBytes:(const void *)data length:(unsigned long)length;
+ (instancetype)dataWithContentsOfFile:(NSString *)path;
- (_Bool)writeToFile:(NSString *)path atomically:(_Bool)atomic;
- (_Bool)isEqualToData:(NSData *)other;
@end

int main(int argc, char **argv) {
    if (argc != 2) return 1;
    @autoreleasepool {
        NSString *dir = [NSHomeDirectory() stringByAppendingPathComponent:
                        [NSString stringWithUTF8String:"Documents/存档/Session 1"]];
        NSString *path = [dir stringByAppendingPathComponent:[NSString stringWithUTF8String:"state.bin"]];
        if (!path) return 2;
        static const char initial[] = "first\0revision\n";
        static const char updated[] = "next\0\xff\n";
        NSData *first = [NSData dataWithBytes:initial length:sizeof initial - 1];
        NSData *next = [NSData dataWithBytes:updated length:sizeof updated - 1];
        if (!strcmp(argv[1], "create")) {
            if (![[NSFileManager defaultManager] createDirectoryAtPath:dir withIntermediateDirectories:1
                                                           attributes:0 error:0]) return 3;
            if (![first writeToFile:path atomically:1]) return 4;
        } else if (!strcmp(argv[1], "replace")) {
            if (![[NSData dataWithContentsOfFile:path] isEqualToData:first]) return 5;
            if (![next writeToFile:path atomically:1]) return 6;
        } else if (!strcmp(argv[1], "verify")) {
            if (![[NSData dataWithContentsOfFile:path] isEqualToData:next]) return 7;
        } else return 1;
        return write(1, "persistence ok\n", 15) == 15 ? 0 : 8;
    }
}
