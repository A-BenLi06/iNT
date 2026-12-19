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

int main(int argc, char **argv) {
    @autoreleasepool {
        UIPasteboard *board = [UIPasteboard generalPasteboard];
        if (!board || board.string.length) return 1;
        if (!replaceText(board, @"书架\n第二行 📖")) return 2;
        // 192 KiB in UTF-8 forces XPC to transfer a memory entry in both
        // directions, including the data provider's reply.
        NSString *bulk = @"汉";
        for (unsigned i = 0; i < 16; ++i) bulk = [bulk stringByAppendingString:bulk];
        if (!replaceText(board, bulk)) return 4;
        if (argc == 2 && !strcmp(argv[1], "hold")) {
            extern int open(const char *, int, ...);
            extern int close(int);
            long generation = board.changeCount;
            NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:45];
            for (;;) {
                int fd = open("/Data/continue", 0);
                if (fd >= 0) {
                    close(fd);
                    break;
                }
                if (deadline.timeIntervalSinceNow <= 0) return 7;
                @autoreleasepool {
                    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
                }
            }
            UIPasteboard *survivor = [UIPasteboard generalPasteboard];
            if (survivor.changeCount != generation || ![bulk isEqualToString:survivor.string]) return 8;
        }
        // The provider serves at most 256 KiB. Metadata for an oversized
        // item can advance the generation, but no bytes should be returned.
        NSString *limit = @"abcd";
        for (unsigned i = 0; i < 16; ++i) limit = [limit stringByAppendingString:limit];
        if (!replaceText(board, limit)) return 5;
        long before = board.changeCount;
        board.string = [limit stringByAppendingString:@"x"];
        UIPasteboard *fresh = [UIPasteboard generalPasteboard];
        if (fresh.changeCount <= before || fresh.string.length) return 6;
        NSString *next = [@"replacement " stringByAppendingString:[NSUUID UUID].UUIDString];
        if (!replaceText(board, next)) return 3;
        // Leave the value set. A second launch with the same data container
        // must still observe an empty general pasteboard at the start.
        printf("private general board: empty, Unicode, 192 KiB, 256 KiB limit, replacement\n");
        return 0;
    }
}
