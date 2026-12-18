// SPDX-License-Identifier: GPL-3.0-or-later
// Presentation tracking and UIKit delivery adapted from ioswine's
// document_picker_delivery.c and document_picker_placeholder.h (MIT,
// Copyright (c) 2026 ioswine contributors, see third_party/ioswine/LICENSE).
#include "present.h"
#include "picker.h"

extern Class objc_getClass(const char *);
extern id objc_retain(id);
extern void objc_release(id);
extern int open(const char *, int, ...);
extern int close(int);
extern long long lseek(int, long long, int);

__attribute__((objc_root_class))
@interface NSObject
+ (_Bool)respondsToSelector:(SEL)selector;
- (_Bool)respondsToSelector:(SEL)selector;
- (_Bool)isKindOfClass:(Class)cls;
@end
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)bytes;
- (const char *)UTF8String;
@end
@interface NSArray : NSObject
+ (instancetype)arrayWithObject:(id)object;
+ (instancetype)arrayWithObjects:(const id *)objects count:(unsigned long)count;
- (unsigned long)count;
- (id)objectAtIndex:(unsigned long)index;
@end
@interface NSURL : NSObject
+ (instancetype)fileURLWithPath:(NSString *)path isDirectory:(_Bool)directory;
@end
@interface UTType : NSObject
+ (instancetype)typeWithIdentifier:(NSString *)identifier;
- (NSString *)preferredFilenameExtension;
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
@interface UIWindow : NSObject
- (UIViewController *)rootViewController;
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
static NSURL *importedURL(const char *path, int length, long long maxBytes) {
    static const char prefix[] = "/Data/tmp/Inbox/";
    if (length <= 0 || (unsigned)length >= IUWP_DOCUMENT_PATH || path[length]) return 0;
    unsigned start = sizeof prefix - 1;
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
    return importedURL(path, length, IUWP_PHOTO_MAX_BYTES);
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
        urls[i] = importedURL(path, (int)length, 0);
        if (!urls[i]) return 0;
    }
    return [objc_getClass("NSArray") arrayWithObjects:urls count:(unsigned long)count];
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
            NSURL *url = importedURL(path, length, 0);
            if (url) urls = [objc_getClass("NSArray") arrayWithObject:url];
        }
    } else iuwp_decline_document();
    if (urls) [picker _callDelegateWithSelectedURLsAndDismiss:urls];
    else [picker _didTapCancel];
    return 1;
}
