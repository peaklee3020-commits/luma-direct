#pragma once

// Both the window and the fullscreen overlay use the same session-local IDs.
// Reuse the buttons while the directory is unchanged, including during drags.
static NSString* screenName(const LDDisplayList& screens, unsigned index) {
    const auto& d = screens.displays[index];
    if (d.flags & LD_DISPLAY_VIRTUAL)
        return d.width == 3840 && d.height == 2160   ? @"4K 虚拟屏"
               : d.width == 2560 && d.height == 1440 ? @"2K 虚拟屏"
                                                     : @"虚拟屏";
    if (d.flags & LD_DISPLAY_MAIN)
        return @"主屏";
    unsigned ordinal = 1, count = 0;
    for (unsigned i = 0; i < screens.count; ++i)
        if (!(screens.displays[i].flags & (LD_DISPLAY_VIRTUAL | LD_DISPLAY_MAIN)))
            ++count;
    if (count == 1)
        return @"副屏";
    for (unsigned i = 0; i < index; ++i)
        if (!(screens.displays[i].flags & (LD_DISPLAY_VIRTUAL | LD_DISPLAY_MAIN)))
            ++ordinal;
    return [NSString stringWithFormat:@"副屏 %u", ordinal];
}
static NSString* screenDetail(const LDDisplayList& screens, unsigned index) {
    auto& d = screens.displays[index];
    return [NSString stringWithFormat:@"%@  ·  %u × %u", screenName(screens, index), d.width, d.height];
}
static NSString* displayWarning(const LDDisplayList& screens) {
    for (unsigned i = 0; i < screens.count; ++i) {
        if (screens.displays[i].flags & LD_DISPLAY_NEEDS_DRIVER)
            return @"主屏保持原分辨率。可在 Windows 被控端安装虚拟显示驱动。";
        if (screens.displays[i].flags & LD_DISPLAY_UNAVAILABLE)
            return @"无法应用所选分辨率，正在使用远端主屏的实际分辨率。";
    }
    return @"";
}
@interface LDDisplayTabs : NSView
- (instancetype)initWithOwner:(id)owner;
- (CGFloat)arrange:(const LDDisplayList&)screens width:(CGFloat)width;
- (Action*)actionAt:(NSPoint)point;
@end
@implementation LDDisplayTabs {
    __weak id _owner;
    LDDisplayList _shown;
    unsigned _visibleCount;
}
- (instancetype)initWithOwner:(id)owner {
    if ((self = [super initWithFrame:NSZeroRect])) {
        _owner = owner;
        self.hidden = YES;
    }
    return self;
}
- (CGFloat)arrange:(const LDDisplayList&)screens width:(CGFloat)width {
    const CGFloat slot = 80, extra = 36;
    if (screens.count < 2 || width < 56) {
        self.hidden = YES;
        return 0;
    }
    self.hidden = NO;
    unsigned count = std::min(4u, screens.count);
    if (count < screens.count || count * slot - 4 > width)
        count = std::min<unsigned>(count, (width - extra) / slot);
    const CGFloat used = count ? count * slot - 4 + (count < screens.count ? extra : 0) : 56;
    if (_visibleCount == count && !memcmp(&_shown, &screens, sizeof screens))
        return used;
    _shown = screens;
    _visibleCount = count;
    for (NSView* item in self.subviews.copy)
        [item removeFromSuperview];
    [self setFrameSize:NSMakeSize(used, 30)];
    const unsigned focus = screens.pending ? screens.pending : screens.active;
    unsigned selected = 0;
    for (unsigned n = 0; n < screens.count; ++n)
        if (screens.displays[n].id == focus)
            selected = n;
    for (unsigned n = 0; n < count; ++n) {
        unsigned i = n + 1 == count && selected >= count ? selected : n;
        auto& d = screens.displays[i];
        NSString* title = d.id == screens.pending ? @"切换中…" : screenName(screens, i);
        Action* tab = button(self, NSMakeRect(n * slot, 0, slot - 4, 30), title, _owner,
                             @selector(selectRemoteDisplay:), focus == d.id ? 0x2456c7 : 0x313136, 0xffffff);
        tab.tag = d.id;
        tab.toolTip = screenDetail(screens, i);
        tab.accessibilityLabel = tab.toolTip;
        tab.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
        tab.enabled = !screens.pending;
    }
    if (count < screens.count) {
        auto more = button(self, NSMakeRect(count * slot, 0, count ? extra - 4 : used, 30),
                           count ? @"…" : @"屏幕 ▾", _owner, @selector(screenMenu:), 0x313136, 0xffffff);
        more.enabled = !screens.pending;
        more.toolTip = [@"切换屏幕，当前为 " stringByAppendingString:screenDetail(screens, selected)];
        more.accessibilityLabel = more.toolTip;
    }
    return used;
}
- (Action*)actionAt:(NSPoint)p {
    if (!self.hidden && NSPointInRect(p, self.bounds))
        for (Action* tab in self.subviews)
            if (NSPointInRect(p, tab.frame))
                return tab;
    return nil;
}
@end
