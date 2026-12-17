// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from ioswine libsystem_kernel/src/keyboard.c. Resolve focus at
// delivery on UIKit's main thread. No responder hooks or cached view pointers.
#include "../../src/guest/present.h"

extern Class objc_getClass(const char *);

__attribute__((objc_root_class))
@interface NSObject
- (_Bool)respondsToSelector:(SEL)selector;
- (_Bool)isKindOfClass:(Class)cls;
@end
@interface NSArray : NSObject
- (unsigned long)count;
- (id)objectAtIndex:(unsigned long)index;
@end
@interface NSString : NSObject
+ (instancetype)stringWithCharacters:(const uint16_t *)characters length:(unsigned long)length;
@end
@interface UIView : NSObject
- (id)firstResponder;
- (NSArray *)subviews;
- (_Bool)isFirstResponder;
- (_Bool)resignFirstResponder;
- (_Bool)isEditable;
- (void)insertText:(NSString *)text;
- (void)deleteBackward;
- (id)delegate;
@end
@protocol FieldDelegate
- (_Bool)textFieldShouldReturn:(UIView *)field;
@end

static UIView *firstResponder(UIView *view, unsigned depth, unsigned *remaining) {
    if (!view || !depth || !*remaining) return 0;
    --*remaining;
    if ([view isFirstResponder]) return view;
    NSArray *children = [view subviews];
    unsigned long n = [children count];
    for (unsigned long i = 0; i < n && *remaining; ++i) {
        UIView *target = firstResponder([children objectAtIndex:i], depth - 1, remaining);
        if (target) return target;
    }
    return 0;
}

_Bool iuwp_deliver_key(void *keyWindow, const IuwpInput *event) {
    UIView *window = keyWindow;
    // A field can delegate editing to an internal view. Ask the key window
    // for the public control, with a bounded hierarchy walk as a fallback.
    UIView *target = [window respondsToSelector:@selector(firstResponder)] ? [window firstResponder] : 0;
    unsigned remaining = 2048;
    if (!target) target = firstResponder(window, 32, &remaining);
    if (![target respondsToSelector:@selector(insertText:)] ||
        ![target respondsToSelector:@selector(deleteBackward)]) return 0;
    if (event->key == IUWP_KEY_ESCAPE) return [target resignFirstResponder];
    if ([target respondsToSelector:@selector(isEditable)] && ![target isEditable]) return 0;
    if (event->key == IUWP_KEY_DELETE) {
        [target deleteBackward];
        return 1;
    }
    if (event->key == IUWP_KEY_RETURN && [target isKindOfClass:objc_getClass("UITextField")]) {
        id delegate = [target delegate];
        if ([delegate respondsToSelector:@selector(textFieldShouldReturn:)] &&
            ![delegate textFieldShouldReturn:target]) return 0;
        if (![target isFirstResponder]) return 1; // The delegate moved focus.
    }
    // UIKit handles editingDidEndOnExit for a field and line breaks in a view.
    const uint16_t newline = '\n';
    _Bool enter = event->key == IUWP_KEY_RETURN;
    NSString *text = [objc_getClass("NSString") stringWithCharacters:enter ? &newline : event->text
                                                             length:enter ? 1 : event->length];
    if (text) [target insertText:text];
    return text != 0;
}
