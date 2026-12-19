// SPDX-License-Identifier: GPL-3.0-or-later
// Presentation tracking and UIKit delivery adapted from ioswine's
// document_picker_delivery.c and document_picker_placeholder.h (MIT,
// Copyright (c) 2026 ioswine contributors, see third_party/ioswine/LICENSE).
#include "present.h"
#include "picker.h"

extern Class objc_getClass(const char *);
extern id objc_retain(id);
extern void objc_release(id);
extern void *iuwp_key_window(void);
extern int open(const char *, int, ...);
extern int close(int);
extern long long lseek(int, long long, int);

__attribute__((objc_root_class))
@interface NSObject
+ (id)alloc;
+ (_Bool)respondsToSelector:(SEL)selector;
- (_Bool)respondsToSelector:(SEL)selector;
- (_Bool)isKindOfClass:(Class)cls;
@end
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)bytes;
- (const char *)UTF8String;
- (unsigned long)length;
- (_Bool)isEqualToString:(NSString *)other;
- (long)caseInsensitiveCompare:(NSString *)other;
@end
@interface NSArray : NSObject
+ (instancetype)arrayWithObject:(id)object;
+ (instancetype)arrayWithObjects:(const id *)objects count:(unsigned long)count;
- (unsigned long)count;
- (id)objectAtIndex:(unsigned long)index;
@end
@interface NSDictionary : NSObject
+ (instancetype)dictionary;
- (id)objectForKey:(NSString *)key;
@end
@interface NSBundle : NSObject
+ (instancetype)mainBundle;
- (id)objectForInfoDictionaryKey:(NSString *)key;
@end
@interface NSSet : NSObject
+ (instancetype)setWithObjects:(const id *)objects count:(unsigned long)count;
@end
@interface NSURL : NSObject
+ (instancetype)fileURLWithPath:(NSString *)path isDirectory:(_Bool)directory;
- (NSString *)pathExtension;
@end
@interface UTType : NSObject
+ (instancetype)typeWithIdentifier:(NSString *)identifier;
+ (instancetype)typeWithFilenameExtension:(NSString *)extension;
- (NSString *)preferredFilenameExtension;
- (_Bool)conformsToType:(UTType *)type;
@end
@interface DOCRemoteViewController : NSObject
+ (id)serviceExtension;
@end
@interface UIViewController : NSObject
- (UIViewController *)presentedViewController;
- (UIViewController *)presentingViewController;
- (id)presentationController;
- (_Bool)isBeingPresented;
- (_Bool)isBeingDismissed;
@end
@interface UIScene : NSObject
- (long)activationState;
- (id)delegate;
- (id)_FBSScene;
- (void)scene:(id)scene didReceiveActions:(NSSet *)actions;
@end
@interface UIWindow : NSObject
- (UIViewController *)rootViewController;
- (UIScene *)windowScene;
@end
@interface UIApplication : NSObject
+ (instancetype)sharedApplication;
- (long)applicationState;
- (id)delegate;
- (void)_applicationOpenURL:(NSURL *)url payload:(NSDictionary *)payload;
@end
@interface UISceneOpenURLOptions : NSObject
+ (instancetype)_optionsFromDictionary:(NSDictionary *)options;
@end
@interface UIOpenURLAction : NSObject
- (instancetype)initWithURL:(NSURL *)url openURLOptions:(UISceneOpenURLOptions *)options
  workspaceOriginatingProcess:(id)process responder:(id)responder;
@end
@interface UIDocumentPickerViewController : UIViewController
- (unsigned long)documentPickerMode;
- (_Bool)allowsMultipleSelection;
- (NSArray *)documentTypes;
- (void)_callDelegateWithSelectedURLsAndDismiss:(NSArray *)urls;
- (void)_didTapCancel;
@end

// Some UIKit versions store UTI strings even for initForOpeningContentTypes:.
// Leave the host filter unrestricted for broad types such as public.data
// that have no preferred extension.
static _Bool filenameExtensions(NSArray *types, char *out) {
    unsigned long count = [types count];
    if (!count || count > IUWP_DOCUMENT_TYPES) return 0;
    Class ut = objc_getClass("UTType");
    unsigned used = 0;
    for (unsigned long i = 0; i < count; ++i) {
        id type = [types objectAtIndex:i];
        if ([type isKindOfClass:objc_getClass("NSString")] &&
            [ut respondsToSelector:@selector(typeWithIdentifier:)]) type = [ut typeWithIdentifier:type];
        if (![type respondsToSelector:@selector(preferredFilenameExtension)]) return 0;
        const char *ext = [[type preferredFilenameExtension] UTF8String];
        if (!ext || !*ext) return 0;
        if (used) out[used++] = ';';
        while (*ext) {
            unsigned char c = *ext++;
            if (used >= IUWP_DOCUMENT_TYPES - 1 || c <= 32 || c == 127 || c == '.' ||
                c == ';' || c == '*' || c == '?' || c == '/' || c == '\\' || c == ':') return 0;
            out[used++] = (char)c;
        }
    }
    out[used] = 0;
    return 1;
}

// Each URL must refer to a staged file in the application's Inbox.
static NSURL *importedURL(const char *path, int length, long long maxBytes, _Bool persistent) {
    static const char temporary[] = "/Data/tmp/Inbox/", documents[] = "/Data/Documents/Inbox/";
    const char *prefix = persistent ? documents : temporary;
    if (length <= 0 || (unsigned)length >= IUWP_DOCUMENT_PATH || path[length]) return 0;
    unsigned start = (persistent ? sizeof documents : sizeof temporary) - 1;
    if ((unsigned)length <= start) return 0;
    for (unsigned i = 0; i < start; ++i) if (path[i] != prefix[i]) return 0;
    unsigned parts = 0;
    for (unsigned i = start; i <= (unsigned)length; ++i) {
        unsigned char c = path[i];
        if (i == (unsigned)length || c == '/') {
            if (i == start || path[i - 1] == '.' || path[i - 1] == ' ') return 0;
            start = i + 1;
            ++parts;
        } else if (c < 32 || c == 127 || c == '\\' || c == ':') return 0;
    }
    if (parts != 2) return 0;
    int fd = open(path, 0); // The guest mount also rejects reparse points.
    if (fd < 0) return 0;
    long long size = maxBytes ? lseek(fd, 0, 2) : 0;
    close(fd);
    if (size < 0 || size > maxBytes) return 0;
    NSString *name = [objc_getClass("NSString") stringWithUTF8String:path];
    return name ? [objc_getClass("NSURL") fileURLWithPath:name isDirectory:0] : 0;
}

id iuwp_pick_photo_url(void) {
    char path[IUWP_DOCUMENT_PATH];
    int length = iuwp_pick_photo(path, sizeof path);
    return importedURL(path, length, IUWP_PHOTO_MAX_BYTES, 0);
}

static NSArray *importDocuments(const char *types) {
    // Only the main run loop services this synchronous request. Keep the
    // large reply buffer off the stack of the per-frame picker check.
    static IuwpDocuments documents;
    int count = iuwp_pick_documents(types, &documents);
    if (count <= 0) return 0;
    id urls[IUWP_DOCUMENT_COUNT];
    for (int i = 0; i < count; ++i) {
        const char *path = documents.paths[i];
        unsigned length = 0;
        while (length < IUWP_DOCUMENT_PATH && path[length]) ++length;
        urls[i] = importedURL(path, (int)length, 0, 0);
        if (!urls[i]) return 0;
    }
    return [objc_getClass("NSArray") arrayWithObjects:urls count:(unsigned long)count];
}


static NSString *text(const char *value) {
    return [objc_getClass("NSString") stringWithUTF8String:value];
}

static _Bool isArray(id value) {
    return [value isKindOfClass:objc_getClass("NSArray")];
}

static _Bool isDictionary(id value) {
    return [value isKindOfClass:objc_getClass("NSDictionary")];
}

static _Bool isString(id value) {
    return [value isKindOfClass:objc_getClass("NSString")];
}

static _Bool matchesExtension(id tags, NSString *extension) {
    if (isString(tags)) return [tags caseInsensitiveCompare:extension] == 0;
    if (!isArray(tags)) return 0;
    for (unsigned long i = 0; i < [tags count]; ++i) {
        NSString *tag = [tags objectAtIndex:i];
        if (isString(tag) && [tag caseInsensitiveCompare:extension] == 0) return 1;
    }
    return 0;
}

static _Bool matchesDeclaredTags(NSArray *declarations, NSString *identifier, NSString *extension) {
    if (!isArray(declarations)) return 0;
    for (unsigned long i = 0; i < [declarations count]; ++i) {
        NSDictionary *declaration = [declarations objectAtIndex:i];
        if (!isDictionary(declaration)) continue;
        NSString *name = [declaration objectForKey:text("UTTypeIdentifier")];
        if (!isString(name) || ![name isEqualToString:identifier]) continue;
        NSDictionary *tags = [declaration objectForKey:text("UTTypeTagSpecification")];
        if (isDictionary(tags) && matchesExtension([tags objectForKey:text("public.filename-extension")], extension))
            return 1;
    }
    return 0;
}

static _Bool acceptsDocument(NSBundle *bundle, NSArray *declarations, NSURL *url) {
    NSString *extension = [url pathExtension];
    if (![extension length]) return 0;
    Class ut = objc_getClass("UTType");
    UTType *fileType = [ut respondsToSelector:@selector(typeWithFilenameExtension:)] ?
        [ut typeWithFilenameExtension:extension] : 0;
    NSArray *exported = [bundle objectForInfoDictionaryKey:text("UTExportedTypeDeclarations")];
    NSArray *imported = [bundle objectForInfoDictionaryKey:text("UTImportedTypeDeclarations")];
    for (unsigned long i = 0; i < [declarations count]; ++i) {
        NSDictionary *entry = [declarations objectAtIndex:i];
        if (!isDictionary(entry)) continue;
        NSString *role = [entry objectForKey:text("CFBundleTypeRole")];
        if (role && (!isString(role) ||
            (![role isEqualToString:text("Viewer")] && ![role isEqualToString:text("Editor")]))) continue;
        NSString *rank = [entry objectForKey:text("LSHandlerRank")];
        if (rank && (!isString(rank) || [rank isEqualToString:text("None")])) continue;

        NSArray *types = [entry objectForKey:text("LSItemContentTypes")];
        if (!isArray(types)) {
            if (matchesExtension([entry objectForKey:text("CFBundleTypeExtensions")], extension)) return 1;
            continue;
        }
        for (unsigned long j = 0; j < [types count]; ++j) {
            NSString *identifier = [types objectAtIndex:j];
            if (!isString(identifier) || ![identifier length]) continue;
            UTType *allowed = [ut respondsToSelector:@selector(typeWithIdentifier:)] ?
                [ut typeWithIdentifier:identifier] : 0;
            if ((allowed && [fileType conformsToType:allowed]) ||
                matchesDeclaredTags(exported, identifier, extension) ||
                matchesDeclaredTags(imported, identifier, extension))
                return 1;
        }
    }
    return 0;
}

static _Bool openSceneDocuments(UIScene *scene, NSDictionary *settings, NSURL **urls, unsigned count) {
    id delegate = [scene delegate];
    if ([scene activationState] != 0 || ![delegate respondsToSelector:@selector(scene:openURLContexts:)] ||
        ![scene respondsToSelector:@selector(_FBSScene)] ||
        ![scene respondsToSelector:@selector(scene:didReceiveActions:)]) return 0;
    id frontboard = [scene _FBSScene];
    Class actionClass = objc_getClass("UIOpenURLAction");
    Class optionsClass = objc_getClass("UISceneOpenURLOptions");
    if (!frontboard || !actionClass ||
        ![optionsClass respondsToSelector:@selector(_optionsFromDictionary:)]) return 0;
    // Use UIKit's incoming action path. UIKit creates the URL contexts and
    // calls the active scene delegate with a normal document-open request.
    UISceneOpenURLOptions *options = [optionsClass _optionsFromDictionary:settings];
    if (!options) return 0;
    id actions[IUWP_DOCUMENT_COUNT];
    unsigned n = 0;
    for (unsigned i = 0; i < count; ++i) {
        UIOpenURLAction *action = [actionClass alloc];
        if ([action respondsToSelector:@selector(initWithURL:openURLOptions:workspaceOriginatingProcess:responder:)]) {
            action = [action initWithURL:urls[i] openURLOptions:options workspaceOriginatingProcess:0 responder:0];
            if (action) actions[n++] = action;
        } else objc_release(action);
    }
    if (n) [scene scene:frontboard didReceiveActions:[objc_getClass("NSSet") setWithObjects:actions count:n]];
    for (unsigned i = 0; i < n; ++i) objc_release(actions[i]);
    return n != 0;
}

_Bool iuwp_open_dropped_documents(void *keyWindow) {
    static IuwpDocuments documents;
    int count = iuwp_take_document_drop(&documents);
    if (count <= 0 || !keyWindow) return 0;
    UIApplication *app = [objc_getClass("UIApplication") sharedApplication];
    if ([app applicationState] != 0) return 0;
    NSBundle *bundle = [objc_getClass("NSBundle") mainBundle];
    NSArray *declarations = [bundle objectForInfoDictionaryKey:text("CFBundleDocumentTypes")];
    if (!isArray(declarations) || ![declarations count]) return 0;

    NSURL *urls[IUWP_DOCUMENT_COUNT];
    unsigned n = 0;
    for (int i = 0; i < count; ++i) {
        const char *path = documents.paths[i];
        unsigned length = 0;
        while (length < IUWP_DOCUMENT_PATH && path[length]) ++length;
        NSURL *url = importedURL(path, (int)length, 0, 1);
        if (url && acceptsDocument(bundle, declarations, url)) urls[n++] = url;
    }
    if (!n || iuwp_key_window() != keyWindow || [app applicationState] != 0) return 0;
    NSDictionary *settings = [objc_getClass("NSDictionary") dictionary];
    UIScene *scene = [(UIWindow *)keyWindow windowScene];
    if ([scene delegate]) return openSceneDocuments(scene, settings, urls, n);
    if ([bundle objectForInfoDictionaryKey:text("UIApplicationSceneManifest")] ||
        ![app respondsToSelector:@selector(_applicationOpenURL:payload:)]) return 0;

    id delegate = [app delegate];
    if (![delegate respondsToSelector:@selector(application:openURL:options:)] &&
        ![delegate respondsToSelector:@selector(application:openURL:sourceApplication:annotation:)] &&
        ![delegate respondsToSelector:@selector(application:handleOpenURL:)]) return 0;
    for (unsigned i = 0; i < n && iuwp_key_window() == keyWindow && [app applicationState] == 0; ++i)
        [app _applicationOpenURL:urls[i] payload:settings];
    return 1;
}

// Called on the main run loop. Each presentation owns one synchronous request
// even when a picker is reused. UIKit handles completion and delegate dispatch.
_Bool iuwp_update_picker(void *keyWindow) {
    static id active;
    static _Bool delivered;
    UIViewController *top = [(UIWindow *)keyWindow rootViewController];
    for (unsigned i = 0; i < 32; ++i) {
        UIViewController *next = [top presentedViewController];
        if (!next) break;
        top = next;
    }
    id presentation = 0;
    id photo = 0;
    if ([top presentingViewController] && ![top presentedViewController]) {
        _Bool document = [top isKindOfClass:objc_getClass("UIDocumentPickerViewController")];
        if (!document) photo = iuwp_find_photo_picker(top);
        if (document || photo) presentation = [top presentationController];
        if ([presentation presentedViewController] != top) presentation = 0;
    }
    if (!presentation && [[active presentedViewController] isBeingDismissed]) return 1;
    if (active != presentation) {
        objc_release(active);
        active = objc_retain(presentation);
        delivered = 0;
        return 1; // Allow the presentation or dismissal completion a turn.
    }
    if (!active) return 0;
    if ([top isBeingPresented] || [top isBeingDismissed]) return 1;
    if (delivered) return 0;
    if (photo) {
        delivered = 1;
        iuwp_deliver_photo(photo, top);
        return 1;
    }
    UIDocumentPickerViewController *picker = (UIDocumentPickerViewController *)top;
    Class remote = objc_getClass("DOCRemoteViewController");
    if ([remote respondsToSelector:@selector(serviceExtension)] && [remote serviceExtension]) return 0;
    if (![picker respondsToSelector:@selector(documentPickerMode)] ||
        ![picker respondsToSelector:@selector(_didTapCancel)]) return 0;
    delivered = 1;
    NSArray *urls = 0;
    // UIDocumentPickerModeImport is the only mode that grants a private copy.
    if ([picker documentPickerMode] == 0 &&
        [picker respondsToSelector:@selector(_callDelegateWithSelectedURLsAndDismiss:)]) {
        char types[IUWP_DOCUMENT_TYPES], path[IUWP_DOCUMENT_PATH];
        if (![picker respondsToSelector:@selector(documentTypes)] ||
            !filenameExtensions([picker documentTypes], types)) types[0] = 0;
        if ([picker respondsToSelector:@selector(allowsMultipleSelection)] && [picker allowsMultipleSelection]) {
            urls = importDocuments(types);
        } else {
            int length = iuwp_pick_document(types, path, sizeof path);
            NSURL *url = importedURL(path, length, 0, 0);
            if (url) urls = [objc_getClass("NSArray") arrayWithObject:url];
        }
    } else iuwp_decline_document();
    if (urls) [picker _callDelegateWithSelectedURLsAndDismiss:urls];
    else [picker _didTapCancel];
    return 1;
}
