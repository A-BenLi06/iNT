// SPDX-License-Identifier: GPL-3.0-or-later
// Gallery setup and picker delivery adapted from ioswine's photos_wiring.h
// and photos_bridge.c (MIT, Copyright (c) 2026 ioswine contributors,
// see third_party/ioswine/LICENSE). The Windows picker supplies a single
// private copy through the same request channel as UIDocumentPicker.
#include "present.h"
#include "picker.h"

extern Class objc_getClass(const char *);
extern void *class_getClassMethod(Class, SEL);
extern void *class_getInstanceMethod(Class, SEL);
extern void *method_setImplementation(void *, void *);
extern id objc_retain(id);
extern void objc_release(id);
extern long write(int, const void *, unsigned long);

__attribute__((objc_root_class))
@interface NSObject
+ (instancetype)alloc;
+ (instancetype)new;
- (id)autorelease;
- (_Bool)respondsToSelector:(SEL)selector;
- (_Bool)isKindOfClass:(Class)cls;
- (_Bool)isEqual:(id)other;
@end
@interface NSString : NSObject
+ (instancetype)stringWithUTF8String:(const char *)bytes;
@end
@interface NSArray : NSObject
+ (instancetype)array;
+ (instancetype)arrayWithObject:(id)value;
- (_Bool)containsObject:(id)value;
- (id)objectAtIndex:(unsigned long)index;
- (unsigned long)count;
@end
@interface NSMutableDictionary : NSObject
+ (instancetype)dictionary;
- (void)setObject:(id)value forKey:(NSString *)key;
@end
@interface NSData : NSObject
+ (instancetype)dataWithContentsOfURL:(id)url;
- (const unsigned char *)bytes;
- (unsigned long)length;
@end
@interface UIImage : NSObject
+ (instancetype)imageWithData:(NSData *)data;
@end
typedef void (^Loaded)(NSData *, id);
@interface NSItemProvider : NSObject
- (void)registerDataRepresentationForTypeIdentifier:(NSString *)type
                                        visibility:(long)visibility
                                       loadHandler:(id (^)(Loaded))handler;
@end
@interface PHPickerResult : NSObject
- (instancetype)_initWithItemProvider:(id)provider itemIdentifier:(id)identifier
                        isAssetResult:(_Bool)asset metadata:(id)metadata;
@end
@interface PHPickerFilter : NSObject
+ (instancetype)imagesFilter;
@end
@interface PHPickerConfiguration : NSObject
- (PHPickerFilter *)filter;
- (long)minimumSelectionLimit;
- (NSArray *)preselectedItemIdentifiers;
- (NSArray *)preselectedAssetIdentifiers;
@end
@interface UIViewController : NSObject
- (id)delegate;
- (id)presentationController;
- (id)presentingViewController;
- (id)presentedViewController;
- (NSArray *)childViewControllers;
- (_Bool)isBeingDismissed;
- (void)dismissViewControllerAnimated:(_Bool)animated completion:(void (^)(void))completion;
@end
@interface UIImagePickerController : UIViewController
+ (_Bool)isSourceTypeAvailable:(long)source;
+ (NSArray *)availableMediaTypesForSourceType:(long)source;
- (long)sourceType;
- (NSArray *)mediaTypes;
- (_Bool)allowsEditing;
- (void)_setupControllersForCurrentSourceTypeWithCompletion:(void (^)(void))completion;
@end
@interface PHPickerViewController : UIViewController
- (void)_setup:(void (^)(void))completion;
- (PHPickerConfiguration *)configuration;
- (void)_finishPickingWithResults:(NSArray *)results action:(long)action error:(id)error;
@end
@interface NSObject (PickerDelegate)
- (void)picker:(id)picker didFinishPicking:(NSArray *)results;
- (void)imagePickerController:(id)picker didFinishPickingMediaWithInfo:(id)info;
- (void)imagePickerControllerDidCancel:(id)picker;
@end

static NSString *string(const char *s) {
    return [objc_getClass("NSString") stringWithUTF8String:s];
}

static _Bool gallery(long source) {
    return source == 0 || source == 2; // Photo library or saved photos album.
}

static _Bool (*available)(id, SEL, long);
static NSArray *(*media)(id, SEL, long);
static void (*legacySetup)(id, SEL, void (^)(void));
static _Bool modernInstalled, trace;

static _Bool sourceAvailable(id cls, SEL cmd, long source) {
    return gallery(source) || available(cls, cmd, source);
}

static NSArray *mediaTypes(id cls, SEL cmd, long source) {
    if (!gallery(source)) return media(cls, cmd, source);
    return [objc_getClass("NSArray") arrayWithObject:string("public.image")];
}

static void setupGallery(UIImagePickerController *picker, SEL cmd, void (^completion)(void)) {
    if (!gallery([picker sourceType])) legacySetup(picker, cmd, completion);
    else if (completion) completion();
}

static void setupPhotos(id picker, SEL cmd, void (^completion)(void)) {
    if (completion) completion();
}

// Only substitute remote gallery setup. Keep UIKit presentation, the
// original picker object and the application's own delegate.
void iuwp_install_photos(_Bool tracing) {
    trace = tracing;
    Class cls = objc_getClass("UIImagePickerController");
    if (cls && !legacySetup) {
        void *setup = class_getInstanceMethod(cls, @selector(_setupControllersForCurrentSourceTypeWithCompletion:));
        void *sources = class_getClassMethod(cls, @selector(isSourceTypeAvailable:));
        void *types = class_getClassMethod(cls, @selector(availableMediaTypesForSourceType:));
        if (setup && sources && types) {
            legacySetup = method_setImplementation(setup, setupGallery);
            available = method_setImplementation(sources, sourceAvailable);
            media = method_setImplementation(types, mediaTypes);
        }
    }
    cls = objc_getClass("PHPickerViewController");
    if (cls && !modernInstalled) {
        void *setup = class_getInstanceMethod(cls, @selector(_setup:));
        if (setup) modernInstalled = method_setImplementation(setup, setupPhotos) != 0;
    }
}

static _Bool photoPicker(id picker) {
    return (modernInstalled && [picker isKindOfClass:objc_getClass("PHPickerViewController")]) ||
        (legacySetup && [picker isKindOfClass:objc_getClass("UIImagePickerController")] &&
         gallery([picker sourceType]));
}

id iuwp_find_photo_picker(id presented) {
    // Check the picker itself first. UIImagePickerController is a navigation
    // controller, while SwiftUI may embed a picker in a presented container.
    if (!modernInstalled) iuwp_install_photos(trace);
    if (photoPicker(presented)) return presented;
    NSArray *children = [presented childViewControllers];
    unsigned long count = [children count];
    for (unsigned long i = 0; i < count && i < 8; ++i) {
        id child = [children objectAtIndex:i];
        if (photoPicker(child)) return child;
    }
    return 0;
}

static _Bool acceptsImages(id picker, _Bool modern) {
    if (!modern) return ![picker allowsEditing] &&
        [[picker mediaTypes] containsObject:string("public.image")];
    PHPickerConfiguration *config = [picker configuration];
    if (!config) return 0;
    // PHPickerConfiguration on iOS 27.3 returns NSNotFound (NSIntegerMax)
    // when the application leaves this optional lower bound unspecified.
    if ([config respondsToSelector:@selector(minimumSelectionLimit)]) {
        long minimum = [config minimumSelectionLimit];
        if (minimum != INT64_MAX && minimum > 1) return 0;
    }
    if (([config respondsToSelector:@selector(preselectedItemIdentifiers)] &&
            [[config preselectedItemIdentifiers] count]) ||
        ([config respondsToSelector:@selector(preselectedAssetIdentifiers)] &&
            [[config preselectedAssetIdentifiers] count])) return 0;
    PHPickerFilter *filter = [config filter];
    return !filter || [filter isEqual:[objc_getClass("PHPickerFilter") imagesFilter]];
}

static NSString *imageType(NSData *data) {
    const unsigned char *p = [data bytes];
    if (!p || [data length] < 8) return 0;
    if (p[0] == 0xff && p[1] == 0xd8 && p[2] == 0xff) return string("public.jpeg");
    if (p[0] == 0x89 && p[1] == 'P' && p[2] == 'N' && p[3] == 'G' &&
        p[4] == 13 && p[5] == 10 && p[6] == 26 && p[7] == 10) return string("public.png");
    return 0;
}

static PHPickerResult *modernResult(NSData *data, NSString *type) {
    NSItemProvider *provider = [[objc_getClass("NSItemProvider") new] autorelease];
    if (![provider respondsToSelector:@selector(registerDataRepresentationForTypeIdentifier:visibility:loadHandler:)])
        return 0;
    // The provider copies the block, keeping the original immutable bytes
    // alive for loads on another queue after dismissal. Own-process only.
    [provider registerDataRepresentationForTypeIdentifier:type visibility:3 loadHandler:^id(Loaded done) {
        if (done) done(data, 0);
        return 0;
    }];
    PHPickerResult *result = [objc_getClass("PHPickerResult") alloc];
    if (![result respondsToSelector:@selector(_initWithItemProvider:itemIdentifier:isAssetResult:metadata:)]) {
        objc_release(result);
        return 0;
    }
    return [[result _initWithItemProvider:provider itemIdentifier:0 isAssetResult:0 metadata:0] autorelease];
}

void iuwp_deliver_photo(id picker, id presented) {
    _Bool modern = [picker isKindOfClass:objc_getClass("PHPickerViewController")];
    id url = 0;
    if (acceptsImages(picker, modern)) url = iuwp_pick_photo_url();
    else iuwp_decline_document();
    NSData *data = url ? [objc_getClass("NSData") dataWithContentsOfURL:url] : 0;
    NSString *type = imageType(data);
    UIImage *image = type ? [objc_getClass("UIImage") imageWithData:data] : 0;
    // The delegate may release either object and present another controller.
    objc_retain(picker);
    objc_retain(presented);
    id delegate = objc_retain([picker delegate]);
    id presentation = [presented presentationController];
    if (modern) {
        id result = image ? modernResult(data, type) : 0;
        Class array = objc_getClass("NSArray");
        NSArray *items = result ? [array arrayWithObject:result] : [array array];
        if ([picker respondsToSelector:@selector(_finishPickingWithResults:action:error:)])
            [picker _finishPickingWithResults:items action:result ? 1 : 2 error:0];
        else if ([delegate respondsToSelector:@selector(picker:didFinishPicking:)])
            [delegate picker:picker didFinishPicking:items];
    } else if (image && [delegate respondsToSelector:@selector(imagePickerController:didFinishPickingMediaWithInfo:)]) {
        NSMutableDictionary *info = [objc_getClass("NSMutableDictionary") dictionary];
        [info setObject:string("public.image") forKey:string("UIImagePickerControllerMediaType")];
        [info setObject:url forKey:string("UIImagePickerControllerImageURL")];
        [info setObject:image forKey:string("UIImagePickerControllerOriginalImage")];
        [delegate imagePickerController:picker didFinishPickingMediaWithInfo:info];
    } else if ([delegate respondsToSelector:@selector(imagePickerControllerDidCancel:)]) {
        [delegate imagePickerControllerDidCancel:picker];
    }
    if ([presented presentationController] == presentation &&
        [[presented presentingViewController] presentedViewController] == presented &&
        ![presented presentedViewController] && ![presented isBeingDismissed])
        [presented dismissViewControllerAnimated:0 completion:0];
    objc_release(delegate);
    objc_release(presented);
    objc_release(picker);
    if (trace) {
        static const char message[] = "iUWPUIKit photo request completed\n";
        write(2, message, sizeof message - 1);
    }
}
