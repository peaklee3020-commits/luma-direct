#pragma once
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>

namespace luma::filemove {
// Ask only for the focused element's role and whether its value is
// editable. No text, selection, window title, or Finder paths are read.
inline pid_t finderFileTarget() {
    auto app = NSWorkspace.sharedWorkspace.frontmostApplication;
    if (![app.bundleIdentifier isEqualToString:@"com.apple.finder"] || app.processIdentifier <= 0)
        return 0;
    AXUIElementRef process = AXUIElementCreateApplication(app.processIdentifier);
    if (!process)
        return 0;
    AXUIElementSetMessagingTimeout(process, .06f);
    CFTypeRef element = nullptr;
    auto error = AXUIElementCopyAttributeValue(process, kAXFocusedUIElementAttribute, &element);
    CFRelease(process);
    if (error != kAXErrorSuccess || !element || CFGetTypeID(element) != AXUIElementGetTypeID()) {
        if (element)
            CFRelease(element);
        return 0;
    }
    auto focused = (AXUIElementRef)element;
    AXUIElementSetMessagingTimeout(focused, .06f);
    CFTypeRef role = nullptr;
    Boolean writable = false;
    auto result = AXUIElementCopyAttributeValue(focused, kAXRoleAttribute, &role);
    auto editable = AXUIElementIsAttributeSettable(focused, kAXValueAttribute, &writable);
    CFRelease(focused);
    if (result != kAXErrorSuccess || !role || CFGetTypeID(role) != CFStringGetTypeID()) {
        if (role)
            CFRelease(role);
        return 0;
    }
    NSString* name = CFBridgingRelease(role);
    if (writable || (editable != kAXErrorSuccess && editable != kAXErrorAttributeUnsupported))
        return 0;
    if (![@[
            @"AXList", @"AXOutline", @"AXTable", @"AXBrowser", @"AXScrollArea", @"AXLayoutArea",
            @"AXLayoutItem", @"AXGrid", @"AXRow", @"AXCell", @"AXImage", @"AXGroup"
        ] containsObject:name])
        return 0;
    return app.processIdentifier;
}
} // namespace luma::filemove
