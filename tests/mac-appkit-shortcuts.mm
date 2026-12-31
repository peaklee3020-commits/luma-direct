// The production event source and both NSTextView actions run unmodified.
// No windows, system event posting, activation or user clipboard access.
#import <AppKit/AppKit.h>
#import <objc/runtime.h>
#include "../native/mac/displays.hpp"
#include "../native/mac/input-origin.hpp"
#include "../native/shared/keyboard.hpp"
#include <cassert>
#include <cstdio>

static NSMenu* menu;
static unsigned matches;
static void handleKey(CGEventTapLocation destination, CGEventRef raw) {
    assert(destination == kCGHIDEventTap);
    assert(CGEventGetIntegerValueField(raw, kCGEventSourceUserData) == luma::remoteInputTag);
    NSEvent* event = [NSEvent eventWithCGEvent:raw];
    assert(event);
    if (event.type != NSEventTypeKeyDown || (event.keyCode != 8 && event.keyCode != 9))
        return;
    auto flags = event.modifierFlags & NSEventModifierFlagDeviceIndependentFlagsMask;
    NSString* expected = event.keyCode == 8 ? @"c" : @"v";
    BOOL matched = [menu performKeyEquivalent:event];
    if (!flags) {
        assert(!matched);
        return;
    }
    bool actual = [event.characters isEqualToString:expected];
    bool unmodified = [event.charactersIgnoringModifiers isEqualToString:expected];
    printf("AppKit %s: key=%u flags=%lu characters=%d ignoringModifiers=%d matched=%d\n", expected.UTF8String,
           event.keyCode, (unsigned long)flags, actual, unmodified, (int)matched);
    assert(flags == NSEventModifierFlagCommand && matched);
    ++matches;
}

namespace luma {
namespace {
#define CGEventPost handleKey
#include "input-emitter.inc"
#undef CGEventPost
} // namespace
} // namespace luma

// AppKit looks up a clipboard at application startup and from its standard
// copy: and paste: actions. Replace the class method in this test process
// before starting AppKit. The original implementation is never invoked.
static NSPasteboard* privateBoard;
static id testPasteboard(id, SEL) {
    return privateBoard;
}
static void exercise(const LDInput (&keys)[8]) {
    auto first = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 300, 70)];
    auto second = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 300, 70)];
    first.richText = second.richText = NO;
    NSString* selection = keys[0].x == 227 ? @"复制与粘贴" : @"中文 🖱️ · 右侧 Ctrl";
    NSString* source = [NSString stringWithFormat:@"前缀%@后缀", selection];
    first.string = source;
    [first setSelectedRange:[first.string rangeOfString:selection]];
    second.string = @"粘贴到这里";
    [second setSelectedRange:NSMakeRange(0, second.string.length)];
    assert(!first.window && !second.window);
    menu = [[NSMenu alloc] initWithTitle:@"Fixture"];
    menu.autoenablesItems = NO;
    auto copy = [menu addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    auto paste = [menu addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    copy.target = first;
    paste.target = second;
    copy.keyEquivalentModifierMask = paste.keyEquivalentModifierMask = NSEventModifierFlagCommand;
    [privateBoard clearContents];
    luma::Inject keyboard(.5);
    auto empty = privateBoard.changeCount;
    keyboard.input({LD_KEY, 6, 1});
    keyboard.input({LD_KEY, 6, 0});
    assert(privateBoard.changeCount == empty);
    for (int i = 0; i < 4; ++i)
        keyboard.input(keys[i]);
    assert([[privateBoard stringForType:NSPasteboardTypeString] isEqualToString:selection]);
    assert([second.string isEqualToString:@"粘贴到这里"]);
    for (int i = 4; i < 8; ++i)
        keyboard.input(keys[i]);
    assert([second.string isEqualToString:selection]);
    assert([first.string isEqualToString:source]);
    menu = nil;
}

void verifyAppKitKeys(const LDInput (&keys)[2][8]) {
    assert(NSThread.isMainThread);
    matches = 0;
    @autoreleasepool {
        auto method = class_getClassMethod(NSPasteboard.class, @selector(generalPasteboard));
        assert(method);
        method_setImplementation(method, (IMP)testPasteboard);
        assert(method_getImplementation(method) == (IMP)testPasteboard);
        privateBoard = [NSPasteboard pasteboardWithUniqueName];
        assert(privateBoard);
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
        exercise(keys[0]);
        exercise(keys[1]);
        [privateBoard releaseGlobally];
        privateBoard = nil;
        assert(matches == 4);
        puts("PASS left/right Command+C/V via NSMenu and two NSTextViews with a unique private pasteboard");
    }
}
#ifndef LUMA_TEST_APPKIT_BRIDGE
int main() {
    const LDInput keys[2][8] = {{{LD_KEY, 227, 1},
                                 {LD_KEY, 6, 1},
                                 {LD_KEY, 6, 0},
                                 {LD_KEY, 227, 0},
                                 {LD_KEY, 227, 1},
                                 {LD_KEY, 25, 1},
                                 {LD_KEY, 25, 0},
                                 {LD_KEY, 227, 0}},
                                {{LD_KEY, 231, 1},
                                 {LD_KEY, 6, 1},
                                 {LD_KEY, 6, 0},
                                 {LD_KEY, 231, 0},
                                 {LD_KEY, 231, 1},
                                 {LD_KEY, 25, 1},
                                 {LD_KEY, 25, 0},
                                 {LD_KEY, 231, 0}}};
    verifyAppKitKeys(keys);
}
#endif
