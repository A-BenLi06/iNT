// Reuse ioswine's UI, application delegate and callback counters. Only the
// temporary multi-select test bundle selects the subclass in this file.
#import "../../third_party/ioswine/DocumentPickerProbe/main.m"

@interface NSArray (DocumentBatch)
- (id)objectAtIndex:(NSUInteger)index;
@end
@interface NSURL (DocumentBatch)
- (NSString *)lastPathComponent;
@end
@interface NSString (DocumentBatch)
- (const char *)UTF8String;
@end

@interface MultipleDocuments : DocumentProbePage
@end
@implementation MultipleDocuments
- (void)openFiles {
    if (self.presentedViewController) return;
    ++self.presentations;
    BOOL asCopy = !getenv("PROBE_OPEN_IN_PLACE");
    UIDocumentPickerViewController *picker = [[UIDocumentPickerViewController alloc]
        initForOpeningContentTypes:@[UTTypePlainText] asCopy:asCopy];
    self.lastPicker = picker;
    picker.allowsMultipleSelection = 1;
    picker.delegate = self;
    printf("DocumentPickerProbe: initialized=%d open=%u multiple=%d asCopy=%d\n",
           picker != nil, self.presentations, picker.allowsMultipleSelection, asCopy);
    fflush(0);
    [self presentViewController:picker animated:1 completion:nil];
}

- (void)documentPicker:(UIDocumentPickerViewController *)picker didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls {
    [super documentPicker:picker didPickDocumentsAtURLs:urls];
    for (NSUInteger i = 0; i < urls.count; ++i) {
        NSURL *url = [urls objectAtIndex:i];
        NSData *data = [url isFileURL] ? [NSData dataWithContentsOfURL:url] : nil;
        const unsigned char *bytes = data.bytes;
        printf("DocumentPickerProbe: copy name=%s length=%lu bytes=", url.lastPathComponent.UTF8String, data.length);
        for (NSUInteger j = 0; j < data.length && j < 16; ++j) printf("%02x", bytes[j]);
        printf("\n");
    }
    fflush(0);
}
@end

@interface ProbeSceneDelegate : DocumentProbeScene
@end
@implementation ProbeSceneDelegate
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
      options:(UISceneConnectionOptions *)options {
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
    self.window.rootViewController = [MultipleDocuments new];
    [self.window makeKeyAndVisible];
}
@end
