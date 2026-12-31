#pragma once
// Included in App. All presentation and the final idle reservation run on the main thread.
- (BOOL)updateBusy {
    return _terminating || _viewing.link || _sharing.live || _locked || _consent ||
           (_sharing.link && !_ready) || (_home.attachedSheet && _home.attachedSheet != _updatePanel) ||
           _transferWindow.visible;
}
- (void)scheduleUpdate:(NSTimeInterval)delay {
    [_updateTimer invalidate];
    if (!_updater || _terminating)
        return;
    __weak App* weak = self;
    _updateTimer = [NSTimer scheduledTimerWithTimeInterval:delay
                                                   repeats:NO
                                                     block:^(NSTimer*) {
                                                       [weak pollUpdate];
                                                     }];
}
- (void)checkRelease {
    if (!_updater || !_updater->check())
        return;
    [prefs() setDouble:NSDate.date.timeIntervalSince1970 forKey:@"updateLastChecked"];
    [self scheduleUpdate:0.2];
}
- (void)refreshUpdate {
    if (!_updater)
        return;
    const auto s = _updater->read();
    auto badge = str(luma::updates::badge(s));
    auto button = _dashboard.updateButton;
    if (![button.title isEqual:badge]) {
        button.title = badge;
        button.fg = s.available() ? 0xffffff : 0x52525b;
        button.bg = s.available() ? 0x1d4ed8 : 0xe9e9ed;
        button.needsDisplay = YES;
        _updateMenu.title = s.available() ? @"有可用更新…" : @"检查更新…";
        for (NSMenuItem* entry in _tray.menu.itemArray)
            if (entry.action == @selector(updates:))
                entry.title = _updateMenu.title;
    }
    if (!_updatePanel)
        return;
    const auto text = luma::updates::describe(s, [self updateBusy]);
    _updateHeading.stringValue = str(text.title);
    _updateDetail.stringValue = str(text.detail);
    _upgrade.title = str(text.action);
    _upgrade.enabled = text.enabled;
}
- (void)commitUpdate {
    _installRequested = NO;
    if (!_updater || !_updatePanel || [self updateBusy])
        return;
    auto state = _updater->read();
    if (state.phase != luma::updates::Phase::Ready || !state.prepared)
        return;
    auto installer = std::static_pointer_cast<luma::updates::MacPrepared>(state.prepared);
    if (_sharing.link && !ld_prepare_rebind(_sharing.link->s)) {
        _updateDetail.stringValue = @"有设备正在接入，升级已暂停。请在空闲后再试。";
        return;
    }
    bool waiting = bool(_sharing.link);
    [prefs() synchronize];
    if (installer->replace(luma::updates::relaunchMac)) {
        [NSApp terminate:nil];
        return;
    }
    if (waiting) {
        [self finish:@"升级未完成，正在恢复等待。" error:YES hosting:YES];
        [self resumeWaiting];
    }
    _updater->cancel();
    [self refreshUpdate];
    _updateHeading.stringValue = @"未能启动新版本";
    _updateDetail.stringValue = @"升级未完成。请检查安装位置和签名，或从发布页手动安装。";
    [self scheduleUpdate:1800];
}
- (void)pollUpdate {
    using namespace luma::updates;
    if (!_updater || _terminating)
        return;
    auto state = _updater->read();
    if (_installRequested && state.phase == Phase::Ready) {
        [self commitUpdate];
        if (_terminating || !_updater)
            return;
    }
    if (state.phase == Phase::Failed)
        _installRequested = NO;
    if (!_updatePanel &&
        shouldCheck(uint64_t(NSDate.date.timeIntervalSince1970),
                    uint64_t(std::clamp([prefs() doubleForKey:@"updateLastChecked"], 0., 4294967295.)),
                    [prefs() boolForKey:@"automaticUpdates"], state)) {
        [self checkRelease];
    }
    [self refreshUpdate];
    [self scheduleUpdate:_updater->read().working() ? 0.35 : _updatePanel ? 1 : 1800];
}
- (void)performUpgrade:(id)sender {
    if (!_updater || !_updatePanel)
        return;
    auto state = _updater->read();
    if (state.available()) {
        if ([self updateBusy]) {
            [self refreshUpdate];
            return;
        }
        if (state.phase == luma::updates::Phase::Ready) {
            [self commitUpdate];
            return;
        }
        _installRequested = _updater->download();
        [self scheduleUpdate:0.2];
    } else
        [self checkRelease];
    [self refreshUpdate];
}
- (void)updateOption:(NSButton*)sender {
    [prefs() setBool:sender.state == NSControlStateValueOn forKey:@"automaticUpdates"];
}
- (void)openReleases:(id)sender {
    [NSWorkspace.sharedWorkspace openURL:[NSURL URLWithString:str(luma::updates::releases)]];
}
- (void)closeUpdate:(id)sender {
    if (!_updatePanel)
        return;
    if (_installRequested && _updater)
        _updater->cancel();
    _installRequested = NO;
    [_home endSheet:_updatePanel];
    _updatePanel = nil;
    _updateHeading = _updateDetail = nil;
    _upgrade = nil;
    _updateAutomatic = nil;
    [self refreshUpdate];
    [self scheduleUpdate:1];
}
- (void)buildUpdatePanel {
    _updatePanel = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, 462, 248)
                                              styleMask:NSWindowStyleMaskTitled
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    _updatePanel.title = @"软件更新";
    _updatePanel.releasedWhenClosed = NO;
    auto page = [[Panel alloc] initWithFrame:NSMakeRect(0, 0, 462, 248)];
    page.fill = hex(0xffffff);
    _updatePanel.contentView = page;
    label(page, NSMakeRect(24, 20, 416, 20),
          [@"Luma Direct   ·   当前版本 " stringByAppendingString:str(luma::updates::currentVersion)], 12,
          0x52525b);
    _updateHeading = label(page, NSMakeRect(24, 49, 414, 30), @"", 20, 0x18181b, NSFontWeightSemibold);
    _updateDetail = label(page, NSMakeRect(24, 89, 414, 52), @"", 13, 0x52525b);
    _updateDetail.lineBreakMode = NSLineBreakByWordWrapping;
    _updateDetail.maximumNumberOfLines = 3;
    _updateAutomatic = [NSButton checkboxWithTitle:@"每天自动检查 GitHub 稳定版"
                                            target:self
                                            action:@selector(updateOption:)];
    _updateAutomatic.frame = NSMakeRect(22, 149, 405, 24);
    _updateAutomatic.state =
        [prefs() boolForKey:@"automaticUpdates"] ? NSControlStateValueOn : NSControlStateValueOff;
    [page addSubview:_updateAutomatic];
    box(page, NSMakeRect(0, 187, 462, 61), 0xfafafa);
    button(page, NSMakeRect(17, 201, 98, 33), @"发布说明 ↗", self, @selector(openReleases:), 0xfafafa,
           0x1d4ed8);
    auto close = button(page, NSMakeRect(222, 201, 88, 33), @"关闭", self, @selector(closeUpdate:));
    close.keyEquivalent = @"\033";
    _upgrade = button(page, NSMakeRect(320, 201, 120, 33), @"检查更新", self, @selector(performUpgrade:),
                      0x18181b, 0xffffff);
}
- (void)updates:(id)sender {
    if (!_updater || !_home || _terminating || _consent || _home.attachedSheet)
        return;
    [self showHome:nil];
    [self buildUpdatePanel];
    [_home beginSheet:_updatePanel completionHandler:nil];
    if (!_updater->read().available())
        [self checkRelease];
    [self refreshUpdate];
    [self scheduleUpdate:0.3];
}
