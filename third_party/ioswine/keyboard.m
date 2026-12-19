// SPDX-License-Identifier: GPL-3.0-or-later
// Adapted from ioswine libsystem_kernel/src/keyboard.c. Resolve focus at
// delivery on UIKit's main thread. No responder hooks or cached view pointers.
#include "../../src/guest/present.h"

extern Class objc_getClass(const char *);
extern void *malloc(unsigned long);
extern void free(void *);

__attribute__((objc_root_class))
@interface NSObject
- (_Bool)respondsToSelector:(SEL)selector;
- (_Bool)isKindOfClass:(Class)cls;
@end
@interface NSArray : NSObject
- (unsigned long)count;
- (id)objectAtIndex:(unsigned long)index;
@end
typedef struct { unsigned long location, length; } NSRange;
typedef struct { double x, y, width, height; } CaretRect;
@interface NSString : NSObject
+ (instancetype)stringWithCharacters:(const uint16_t *)characters length:(unsigned long)length;
- (unsigned long)length;
- (NSRange)rangeOfComposedCharacterSequenceAtIndex:(unsigned long)index;
- (void)getCharacters:(uint16_t *)characters range:(NSRange)range;
@end
// SDK-free declarations from ioswine's PasteboardProbe. Resolve the class
// only for explicit transfers, keeping the regular keyboard path independent.
@interface UIPasteboard : NSObject
+ (instancetype)generalPasteboard;
@property(nonatomic, copy) NSString *string;
@end
extern id objc_getAssociatedObject(id, const void *);
extern void objc_setAssociatedObject(id, const void *, id, unsigned long);
@interface NSValue : NSObject
+ (instancetype)valueWithRange:(NSRange)range;
- (NSRange)rangeValue;
@end
@interface UITextRange : NSObject
- (id)start;
- (id)end;
- (_Bool)isEmpty;
@end
@interface UIView : NSObject
- (instancetype)retain;
- (instancetype)autorelease;
- (UIView *)superview;
- (UIView *)window;
- (_Bool)becomeFirstResponder;
- (id)firstResponder;
- (NSArray *)subviews;
- (_Bool)isFirstResponder;
- (_Bool)resignFirstResponder;
- (_Bool)isEditable;
- (_Bool)isEnabled;
- (_Bool)isSelectable;
- (_Bool)isSecureTextEntry;
- (_Bool)isHidden;
- (double)alpha;
- (_Bool)clipsToBounds;
- (CaretRect)bounds;
- (_Bool)canPerformAction:(SEL)action withSender:(id)sender;
- (void)selectAll:(id)sender;
- (UITextRange *)selectedTextRange;
- (UITextRange *)markedTextRange;
- (UIView *)textInputView;
- (CaretRect)caretRectForPosition:(id)position;
- (CaretRect)convertRect:(CaretRect)rect toView:(UIView *)view;
- (void)setSelectedTextRange:(UITextRange *)range;
- (id)beginningOfDocument;
- (id)endOfDocument;
- (long)offsetFromPosition:(id)start toPosition:(id)end;
- (UITextRange *)textRangeFromPosition:(id)start toPosition:(id)end;
- (id)positionFromPosition:(id)position inDirection:(long)direction offset:(long)offset;
- (id)positionFromPosition:(id)position offset:(long)offset;
- (NSString *)text;
- (NSString *)textInRange:(UITextRange *)range;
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

static UIView *keyboardResponder(UIView *window) {
    // A field can delegate editing to an internal view. Use the same UIKit
    // responder for caret geometry and for keyboard delivery.
    UIView *target = [window respondsToSelector:@selector(firstResponder)] ? [window firstResponder] : 0;
    unsigned remaining = 2048;
    return target ? target : firstResponder(window, 32, &remaining);
}

_Bool iuwp_ime_caret_rect(void *keyWindow, double coordinates[4]) {
    UIView *window = keyWindow, *target = keyboardResponder(window);
    if (![target isKindOfClass:objc_getClass("UIView")] || ![target isFirstResponder] ||
        [target window] != window ||
        ([target respondsToSelector:@selector(isEnabled)] && ![target isEnabled]) ||
        ([target respondsToSelector:@selector(isEditable)] && ![target isEditable]) ||
        ([target respondsToSelector:@selector(isSecureTextEntry)] && [target isSecureTextEntry]) ||
        ![target respondsToSelector:@selector(selectedTextRange)] ||
        ![target respondsToSelector:@selector(caretRectForPosition:)]) return 0;
    UITextRange *selection = [target selectedTextRange];
    id position = [selection isEmpty] ? [selection start] : 0;
    if (!position) return 0;
    UIView *view = [target respondsToSelector:@selector(textInputView)] ? [target textInputView] : target;
    if (![view isKindOfClass:objc_getClass("UIView")] || [view window] != window) return 0;
    CaretRect rect = [target caretRectForPosition:position];
    if (!(rect.width > 0 && rect.height > 0)) return 0;
    for (UIView *parent = view; parent; parent = [parent superview]) {
        if ([parent isHidden] || !([parent alpha] > 0)) return 0;
        if (![parent clipsToBounds]) continue;
        CaretRect clip = [parent bounds], visible = [view convertRect:rect toView:parent];
        if (!(visible.x >= clip.x && visible.y >= clip.y &&
              visible.x + visible.width <= clip.x + clip.width &&
              visible.y + visible.height <= clip.y + clip.height)) return 0;
    }
    rect = [view convertRect:rect toView:window];
    coordinates[0] = rect.x;
    coordinates[1] = rect.y;
    coordinates[2] = rect.x + rect.width;
    coordinates[3] = rect.y + rect.height;
    return 1;
}

// A single tap doesn't normally start editing a read-only UITextView.
// For desktop selection shortcuts, ask UIKit for focus on the tapped view.
// Keep the hit target alive only until dispatch of this tap has finished.
void *iuwp_selection_candidate(void *hit) {
    for (UIView *view = hit; view; view = [view superview]) {
        if (![view isKindOfClass:objc_getClass("UITextView")]) continue;
        if ([view isEditable] || ![view isSelectable]) return 0;
        return [[view retain] autorelease];
    }
    return 0;
}

void iuwp_focus_selection(void *window, void *candidate) {
    UIView *view = candidate;
    if (view && [view window] == window && ![view isFirstResponder] &&
        [view isSelectable] && ![view isEditable]) [view becomeFirstResponder];
}

static _Bool selectAll(UIView *target) {
    // Ask the control to select its own content. A read-only UITextView
    // may omit the menu item even though it supports keyboard selection.
    if (![target respondsToSelector:@selector(selectAll:)] ||
        ([target respondsToSelector:@selector(isSelectable)] && ![target isSelectable])) return 0;
    [target selectAll:0];
    return 1;
}

// UIKit orders range endpoints in document order. Remember when Shift
// moved the leading endpoint, without retaining the responder or its text.
static char leadingSelection;
static NSRange offsets(UIView *target, UITextRange *range) {
    return (NSRange){[target offsetFromPosition:[target beginningOfDocument] toPosition:[range start]],
                     [target offsetFromPosition:[range start] toPosition:[range end]]};
}

static _Bool navigate(UIView *target, unsigned key) {
    if (!([target isKindOfClass:objc_getClass("UITextField")] ||
          [target isKindOfClass:objc_getClass("UITextView")]) ||
        ([target respondsToSelector:@selector(isSelectable)] && ![target isSelectable]) ||
        [target markedTextRange]) return 0;
    UITextRange *range = [target selectedTextRange];
    if (!range) return 0;
    enum { layoutRight = 2, layoutLeft = 3 };
    if (key == IUWP_KEY_FORWARD_DELETE) {
        if ([target respondsToSelector:@selector(isEditable)] && ![target isEditable]) return 0;
        if ([range isEmpty]) {
            // Delete in storage order, including RTL runs. UIKit's
            // characterRangeByExtendingPosition can split surrogate pairs.
            id caret = [range end];
            NSRange wanted = offsets(target, range);
            NSString *text = [target text];
            if (wanted.location >= [text length]) return 0;
            NSRange unit = [text rangeOfComposedCharacterSequenceAtIndex:wanted.location];
            if (unit.location != wanted.location || !unit.length) return 0;
            wanted.length = unit.length;
            id next = [target positionFromPosition:caret offset:unit.length];
            if (!next) return 0;
            range = [target textRangeFromPosition:caret toPosition:next];
            if (!range || [range isEmpty]) return 0;
            // Never backspace if the field or its delegate refused the selection.
            [target setSelectedTextRange:range];
            UITextRange *actual = [target selectedTextRange];
            if (!actual || [actual isEmpty] || ![target isFirstResponder]) return 0;
            NSRange got = offsets(target, actual);
            if (got.location != wanted.location || got.length != wanted.length) return 0;
        }
        [target deleteBackward];
        return 1;
    }

    _Bool extend = key >= IUWP_KEY_SELECT_LEFT;
    if (extend) key -= IUWP_KEY_SELECT_LEFT - IUWP_KEY_LEFT;
    _Bool previous = key == IUWP_KEY_LEFT || key == IUWP_KEY_HOME;
    _Bool leading = 0;
    NSValue *saved = objc_getAssociatedObject(target, &leadingSelection);
    if (extend && saved && ![range isEmpty]) {
        NSRange last = [saved rangeValue], current = offsets(target, range);
        leading = last.location == current.location && last.length == current.length;
    }
    id anchor = leading ? [range end] : [range start];
    id cursor = leading ? [range start] : [range end];
    if (key == IUWP_KEY_HOME) cursor = [target beginningOfDocument];
    else if (key == IUWP_KEY_END) cursor = [target endOfDocument];
    else if (!extend && ![range isEmpty]) cursor = previous ? [range start] : [range end];
    else {
        cursor = [target positionFromPosition:cursor inDirection:previous ? layoutLeft : layoutRight offset:1];
    }
    if (!cursor) return 0;
    if (!extend) anchor = cursor;
    leading = [target offsetFromPosition:anchor toPosition:cursor] < 0;
    UITextRange *next = [target textRangeFromPosition:leading ? cursor : anchor
                                         toPosition:leading ? anchor : cursor];
    if (!next) return 0;
    id marker = leading ? [objc_getClass("NSValue") valueWithRange:offsets(target, next)] : 0;
    objc_setAssociatedObject(target, &leadingSelection, marker, 1);
    [target setSelectedTextRange:next];
    return 1;
}

static _Bool sendText(NSString *text) {
    unsigned long length = [text length];
    if (!length || length > IUWP_CLIPBOARD_UNITS) return 0;
    uint16_t *units = malloc(length * sizeof(*units));
    if (!units) return 0;
    [text getCharacters:units range:(NSRange){0, length}];
    int status = iuwp_copy_text(units, (uint32_t)length);
    free(units);
    return status == 0;
}

static _Bool copySelection(UIView *target, _Bool cut) {
    if (([target respondsToSelector:@selector(isSecureTextEntry)] && [target isSecureTextEntry]) ||
        ![target respondsToSelector:@selector(selectedTextRange)] ||
        ![target respondsToSelector:@selector(textInRange:)] ||
        ([target respondsToSelector:@selector(isSelectable)] && ![target isSelectable]) ||
        ![target respondsToSelector:@selector(canPerformAction:withSender:)] ||
        ![target canPerformAction:cut ? @selector(cut:) : @selector(copy:) withSender:0]) return 0;
    UITextRange *range = [target selectedTextRange];
    if (!range || [range isEmpty]) return 0;
    if (!sendText([target textInRange:range])) return 0;
    if (cut) {
        // With an empty selection deleteBackward would remove the preceding character.
        range = [target selectedTextRange];
        if (!range || [range isEmpty] || ![target isFirstResponder]) return 0;
        [target deleteBackward];
    }
    return 1;
}

static NSString *receiveText(void) {
    uint16_t *units = malloc(IUWP_CLIPBOARD_UNITS * sizeof(*units));
    if (!units) return 0;
    int length = iuwp_paste_text(units, IUWP_CLIPBOARD_UNITS);
    NSString *text = 0;
    if (length > 0 && (uint32_t)length <= IUWP_CLIPBOARD_UNITS)
        text = [objc_getClass("NSString") stringWithCharacters:units length:(unsigned long)length];
    free(units);
    return text;
}

static _Bool paste(UIView *target) {
    NSString *text = receiveText();
    // Deliver desktop text as one UIKeyInput edit so UIKit can validate
    // the replacement and notify the delegate.
    if (!text) return 0;
    [target insertText:text];
    return 1;
}

_Bool iuwp_deliver_key(void *keyWindow, const IuwpInput *event) {
    if (event->key == IUWP_KEY_EXPORT_BOARD || event->key == IUWP_KEY_IMPORT_BOARD) {
        UIPasteboard *board = [objc_getClass("UIPasteboard") generalPasteboard];
        if (!board) return 0;
        if (event->key == IUWP_KEY_EXPORT_BOARD) return sendText(board.string);
        NSString *text = receiveText();
        if (!text) return 0;
        board.string = text;
        return 1;
    }
    UIView *target = keyboardResponder(keyWindow);
    if ([target respondsToSelector:@selector(isEnabled)] && ![target isEnabled]) return 0;
    if (event->key >= IUWP_KEY_LEFT && event->key <= IUWP_KEY_FORWARD_DELETE)
        return navigate(target, event->key);
    if (target && event->key != IUWP_KEY_COPY && objc_getAssociatedObject(target, &leadingSelection))
        objc_setAssociatedObject(target, &leadingSelection, 0, 1);
    if (event->key == IUWP_KEY_SELECT_ALL) return selectAll(target);
    if (event->key == IUWP_KEY_COPY) return copySelection(target, 0);
    if (![target respondsToSelector:@selector(insertText:)] ||
        ![target respondsToSelector:@selector(deleteBackward)]) return 0;
    if (event->key == IUWP_KEY_ESCAPE) return [target resignFirstResponder];
    if ([target respondsToSelector:@selector(isEditable)] && ![target isEditable]) return 0;
    if (event->key == IUWP_KEY_CUT) return copySelection(target, 1);
    if (event->key == IUWP_KEY_PASTE) return paste(target);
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
