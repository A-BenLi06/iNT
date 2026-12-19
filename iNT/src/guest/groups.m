// SPDX-License-Identifier: GPL-3.0-or-later
// Private fallback layout from ioswine libsystem_kernel/src/containermanager.h.
// This maps one name to the current installation's own data. It does not
// provide entitlements, a new mount, or an inter-process sharing service.
extern char *getenv(const char *);
extern void *class_getInstanceMethod(Class, SEL);
extern void *method_setImplementation(void *, void *);

__attribute__((objc_root_class))
@interface NSObject
+ (Class)class;
- (id)copy;
@end
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)bytes;
- (_Bool)isEqualToString:(NSString *)other;
- (instancetype)stringByAppendingPathComponent:(NSString *)component;
@end
@interface NSURL : NSObject
+ (instancetype)fileURLWithPath:(NSString *)path isDirectory:(_Bool)directory;
@end
@interface NSFileManager : NSObject
- (NSURL *)containerURLForSecurityApplicationGroupIdentifier:(NSString *)identifier;
- (_Bool)createDirectoryAtPath:(NSString *)path withIntermediateDirectories:(_Bool)parents
                    attributes:(id)attributes error:(id *)error;
@end

static NSString *group;

// Only the validated, explicitly configured name may be used to locate
// a second preferences domain during background termination.
NSString *iuwp_private_group(void) { return group; }

static NSURL *privateGroup(NSFileManager *manager, SEL command, NSString *identifier) {
    if (![group isEqualToString:identifier]) return 0;
    // Never build a path from the requesting object's description or bytes.
    NSString *base = [NSString stringWithUTF8String:"/Data/Library/SharedResources/AppGroups"];
    NSString *path = [base stringByAppendingPathComponent:group];
    if (![manager createDirectoryAtPath:path withIntermediateDirectories:1 attributes:0 error:0]) return 0;
    return [NSURL fileURLWithPath:path isDirectory:1];
}

void iuwp_install_groups(void) {
    const char *name = getenv("IUWP_PRIVATE_APP_GROUP");
    if (!name || group) return;
    unsigned i = 0;
    for (; name[i]; ++i) {
        char c = name[i];
        if (i >= 127 || (i < 6 && c != "group."[i])) return;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) continue;
        if (c == '.' && i && name[i-1] != '.') continue;
        if (c != '_' && c != '-') return;
    }
    if (i <= 6 || name[i-1] == '.') return;
    void *method = class_getInstanceMethod([NSFileManager class],
        @selector(containerURLForSecurityApplicationGroupIdentifier:));
    if (!method) return;
    group = [[NSString stringWithUTF8String:name] copy];
    if (group) method_setImplementation(method, privateGroup);
}
