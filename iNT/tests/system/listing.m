// Use Foundation's URL-based listing twice, with its returned child URL.
extern long write(int, const void *, unsigned long);
__attribute__((objc_root_class))
@interface NSObject
@end
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)text;
- (NSString *)stringByAppendingPathComponent:(NSString *)component;
- (_Bool)isEqualToString:(NSString *)other;
@end
extern NSString *NSHomeDirectory(void);
@interface NSURL : NSObject
+ (instancetype)fileURLWithPath:(NSString *)path isDirectory:(_Bool)isDirectory;
- (NSString *)lastPathComponent;
- (_Bool)hasDirectoryPath;
@end
@interface NSArray : NSObject
- (unsigned long)count;
- (id)firstObject;
@end
@interface NSFileManager : NSObject
+ (instancetype)defaultManager;
- (NSArray *)contentsOfDirectoryAtURL:(NSURL *)url includingPropertiesForKeys:(NSArray *)keys
                              options:(unsigned long)options error:(id *)error;
@end

int main(void) {
    @autoreleasepool {
        NSFileManager *manager = [NSFileManager defaultManager];
        NSString *path = [NSHomeDirectory() stringByAppendingPathComponent:
                          [NSString stringWithUTF8String:"Documents/Local"]];
        NSURL *local = [NSURL fileURLWithPath:path isDirectory:1];
        if (!manager || !local) return 1;
        NSArray *books = [manager contentsOfDirectoryAtURL:local includingPropertiesForKeys:0 options:0 error:0];
        if (!books) return 2;
        if ([books count] != 1) return 3;
        NSURL *book = [books firstObject];
        if (![[book lastPathComponent] isEqualToString:[NSString stringWithUTF8String:"Sample"]]) return 4;
        if (![book hasDirectoryPath]) return 5;
        NSArray *chapters = [manager contentsOfDirectoryAtURL:book includingPropertiesForKeys:0 options:0 error:0];
        if (!chapters) return 6;
        if ([chapters count] != 1) return 7;
        NSURL *chapter = [chapters firstObject];
        if (![[chapter lastPathComponent] isEqualToString:[NSString stringWithUTF8String:"Chapter 1.cbz"]]) return 8;
        if ([chapter hasDirectoryPath]) return 9;
        static const char ok[] = "listing ok\n";
        return write(1, ok, sizeof ok - 1) == sizeof ok - 1 ? 0 : 10;
    }
}
