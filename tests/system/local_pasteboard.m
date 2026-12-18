// The SDK-free declarations are from ioswine's PasteboardProbe.
#import "PasteboardAPI.h"

@interface UIPasteboard (GeneralBoard)
+ (instancetype)generalPasteboard;
@end

static BOOL replaceText(UIPasteboard *board, NSString *text) {
    long before = board.changeCount;
    board.string = text;
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:4];
    do {
        UIPasteboard *fresh = [UIPasteboard generalPasteboard];
        if (fresh.changeCount > before && [text isEqualToString:fresh.string]) return YES;
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
    } while (end.timeIntervalSinceNow > 0);
    return NO;
}

int main(void) {
    @autoreleasepool {
        UIPasteboard *board = [UIPasteboard generalPasteboard];
        if (!board || board.string.length) return 1;
        if (!replaceText(board, @"书架\n第二行 📖")) return 2;
        NSString *next = [@"replacement " stringByAppendingString:[NSUUID UUID].UUIDString];
        if (!replaceText(board, next)) return 3;
        // Leave the value set. A second launch with the same data container
        // must still observe an empty general pasteboard at the start.
        printf("private general board: empty, Unicode, replacement\n");
        return 0;
    }
}
