// Exercise the public pasteboard API from a real button, independently of text fields.
#import "../../third_party/ioswine/EditProbe/EditAPI.h"

@interface UIPasteboard (Text)
@property(nonatomic, copy) NSString *string;
@end
@interface NSString (Units)
- (unsigned short)characterAtIndex:(NSUInteger)index;
- (NSString *)stringByAppendingString:(NSString *)string;
@end
extern int printf(const char *, ...);
extern int fflush(void *);

static NSString *originalText(void) {
    // Force the XPC snapshot path while remaining under the desktop limit.
    NSString *bulk = @"汉";
    for (unsigned i = 0; i < 13; ++i) bulk = [bulk stringByAppendingString:bulk];
    return [@"书架 📚\n第二行 👩‍🔬 e\u0301" stringByAppendingString:bulk];
}
static NSString *const replacement = @"替换值";

static BOOL sameText(NSString *actual, NSString *expected) {
    if (!actual || actual.length != expected.length) return NO;
    for (NSUInteger i = 0; i < actual.length; ++i)
        if ([actual characterAtIndex:i] != [expected characterAtIndex:i]) return NO;
    return YES;
}

@interface BoardAppDelegate : UIResponder <UIApplicationDelegate>
@end
@implementation BoardAppDelegate
@end

@interface ProbeSceneDelegate : UIResponder <UIWindowSceneDelegate> {
    unsigned step;
    long count;
}
@property(nonatomic, strong) UIWindow *window;
@end
@implementation ProbeSceneDelegate
- (void)scene:(UIScene *)scene willConnectToSession:(UISceneSession *)session
      options:(UISceneConnectionOptions *)options {
    UIButton *button = [UIButton buttonWithType:UIButtonTypeCustom];
    button.backgroundColor = [UIColor blueColor];
    [button setTitle:@"Write original" forState:UIControlStateNormal];
    [button addTarget:self action:@selector(advance:) forControlEvents:UIControlEventTouchUpInside];
    UIViewController *controller = [UIViewController new];
    controller.view = button;
    self.window = [[UIWindow alloc] initWithWindowScene:(UIWindowScene *)scene];
    self.window.rootViewController = controller;
    [self.window makeKeyAndVisible];
}

- (void)advance:(UIButton *)button {
    UIPasteboard *board = [UIPasteboard generalPasteboard];
    if (step == 0) count = board.changeCount;
    // At the last tap the app must only read. Only an explicit import can
    // restore the original value and advance the generation after replacement.
    NSString *expected = step == 1 ? replacement : originalText();
    if (step < 2) board.string = expected;
    UIPasteboard *fresh = [UIPasteboard generalPasteboard];
    BOOL exact = sameText(fresh.string, expected);
    long after = fresh.changeCount;
    printf("BoardProbe: step=%u exact=%d advanced=%d\n", step, exact, after > count);
    fflush(0);
    if (!exact || after <= count) {
        button.backgroundColor = [UIColor blackColor];
        return;
    }
    count = after;
    ++step;
    [button setTitle:step == 1 ? @"Replace" : step == 2 ? @"Check import" : @"Restored"
            forState:UIControlStateNormal];
    if (step == 3) button.backgroundColor = [UIColor greenColor];
}
@end

int main(int argc, char **argv) {
    @autoreleasepool { return UIApplicationMain(argc, argv, nil, @"BoardAppDelegate"); }
}
