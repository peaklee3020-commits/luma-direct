#pragma once
// Included in App's implementation. Never forward a remote event to the
// application responder chain: it could reach the other connection, an
// access grant, a menu shortcut or a modal panel instead of the dashboard.
- (void)resetHomeInput {
    _homePress = {};
    _editingSearch = NO;
    _lastWheel = 0;
}
- (void)remoteHint {
    [self message:@"请在本机操作。远程可查看共享状态、浏览设备和调整性能与键鼠。" error:NO];
}
- (BOOL)canUseSharedHome {
    return _sharing.live && _sharing.link && !_sharing.link->stop && !_sharing.recovering &&
           !(_sharing.features & LD_VIEW_ONLY) && !_terminating && !_consent && !_home.attachedSheet &&
           !NSApp.modalWindow;
}
- (void)closeSessionPage {
    [self resetHomeInput];
    [_dashboard showSessionPane:nil selection:nil];
}
- (void)refreshSessionPage:(LDSessionPane*)page {
    switch (page.page) {
    case HostPage::Web: {
        // Use the effective listener (not a pending rebind), and only the
        // public origin. Never read, create or copy a bearer link here.
        auto rows = luma::webRows(_vault);
        NSString* origin = _listenIP.empty()
                               ? [NSString stringWithFormat:@"所有网卡  ·  HTTPS %u", luma::webPort]
                               : str(luma::webOrigin(_listenIP));
        NSString* status = !_vault ? @"未载入本机访问设置"
                           : !std::any_of(rows.begin(), rows.end(), [](auto& row) { return row.enabled; })
                               ? @"当前没有已启用的链接"
                               : @"共享中  ·  同一时间仅接入一个控制端";
        [page showLinks:rows origin:origin status:status];
        break;
    }
    case HostPage::Access: {
        unsigned flags = _vault ? ld_vault_flags(_vault.get()) : 0;
        NSString* policy = !_vault                       ? @"访问设置未载入"
                           : flags == LD_ACCESS_PERSONAL ? @"已启用 · 个人电脑"
                           : flags == LD_ACCESS_ASK      ? @"固定密码连接需本机确认"
                           : flags == LD_ACCESS_PASSWORD ? @"固定密码验证通过后免确认"
                                                         : @"未启用";
        NSString* network =
            _listenIP.empty()
                ? @"所有网卡"
                : [NSString stringWithFormat:@"%@  ·  %@", str(luma::networkTitle(_bindKey)), str(_listenIP)];
        [page showAccess:policy network:network features:_sharing.features];
        auto login = luma::loginState();
        page.summaryLine.stringValue = login == luma::LoginState::On    ? @"共享中  ·  已开启登录后自动启动"
                                       : login == luma::LoginState::Off ? @"共享中  ·  未开启登录后自动启动"
                                       : login == luma::LoginState::Approval
                                           ? @"共享中  ·  登录项等待系统批准"
                                           : @"共享中  ·  暂时无法读取登录项";
        break;
    }
    case HostPage::Files:
        [page showTransfer:[self transferDataForHost:YES] clipboard:[self clipboardStatusForHost:YES]];
        if (_sharing.clipboardBusy || _viewing.clipboard)
            page.cancel.enabled = NO;
        break;
    case HostPage::Performance:
        page.summaryLine.stringValue = summary(ld_stats(_sharing.link->s), _sharing.link, YES);
        break;
    case HostPage::Details: {
        const auto stats = ld_stats(_sharing.link->s);
        page.summaryLine.stringValue = summary(stats, _sharing.link, YES);
        page.summaryLine.toolTip = page.summaryLine.stringValue;
        [page showDetails:stats];
        break;
    }
    }
}
- (void)openSessionPage:(HostPage)kind selection:(Action*)selection {
    [self resetHomeInput];
    LDSessionPane* page = (LDSessionPane*)_dashboard.sessionPane;
    if (page && page.page == kind && page.session.lock() == _sharing.link) {
        [self refreshSessionPage:page];
        return;
    }
    if (kind == HostPage::Performance && page.returnSettings &&
        page.returnSettings.session.lock() == _sharing.link) {
        [self refreshSessionPage:page.returnSettings];
        [_dashboard showSessionPane:page.returnSettings selection:selection];
        return;
    }
    auto previous = page;
    page = [[LDSessionPane alloc] initWithPage:kind session:_sharing.link owner:self];
    if (kind == HostPage::Details && previous && previous.page == HostPage::Performance &&
        previous.session.lock() == _sharing.link) {
        page.returnSettings = previous;
        page.back.title = @"返回设置";
    }
    [self refreshSessionPage:page];
    [_dashboard showSessionPane:page selection:selection];
}
- (void)sessionCommand:(NSControl*)sender {
    LDSessionPane* page = (LDSessionPane*)_dashboard.sessionPane;
    // Locally opened statistics must be dismissible even for a read-only
    // guest. No other action uses this exception. Remote input still
    // requires canUseSharedHome before reaching any control.
    if (page && page.page == HostPage::Details && sender && sender == page.back) {
        if (page.returnSettings && _sharing.link && page.session.lock() == _sharing.link &&
            [self canUseSharedHome]) {
            [self openSessionPage:HostPage::Performance selection:_settings];
        } else {
            [self closeSessionPage];
        }
        return;
    }
    if (!_sharing.link || !page || !sender || ![sender isDescendantOf:page] || !sender.enabled ||
        sender.hiddenOrHasHiddenAncestor || sender.window != _home || ![self canUseSharedHome] ||
        _homeHidden || _applicationHidden || !_home.visible || _home.miniaturized ||
        (_transferWindow && _transferWindow.parentWindow == _home) || page.session.lock() != _sharing.link ||
        ld_stats(_sharing.link->s).recovering)
        return;
    if (sender == page.back) {
        [self closeSessionPage];
    } else if (sender == page.details) {
        [self openSessionPage:HostPage::Details selection:_settings];
    } else if (sender == page.save) {
        unsigned prior = [self sessionFlags];
        BOOL saved = [page applyDraft];
        [self closeSessionPage];
        if (saved) {
            [self mode];
            [self message:@"性能与键鼠已保存，下次连接生效。" error:NO];
            if (prior != [self sessionFlags])
                [self reconfigureSharing];
        } else {
            [self message:@"本机设置已更改。请重新打开「性能与键鼠」。" error:YES];
        }
    } else if (sender == page.refresh) {
        [self refreshSessionPage:page];
        [self message:@"浏览器访问状态已刷新。" error:NO];
    } else if (sender == page.cancel && !_sharing.clipboardBusy && !_viewing.clipboard) {
        [self transferDataForHost:YES].run(_sharing.link->s, true);
        [self refreshSessionPage:page];
    } else {
        [page adjust:sender];
    }
}
- (void)homeAction:(NSControl*)target {
    if (target == _tray.button) {
        [self showHome:nil];
        return;
    }
    if (target == [_home standardWindowButton:NSWindowMiniaturizeButton]) {
        [_home miniaturize:nil];
        return;
    }
    if (target == [_home standardWindowButton:NSWindowCloseButton] || target == _dashboard.hideHome) {
        [self hideHome:nil];
        return;
    }
    if (target == [_home standardWindowButton:NSWindowZoomButton]) {
        if (_home.styleMask & NSWindowStyleMaskFullScreen)
            [_home toggleFullScreen:nil];
        else
            [_home zoom:nil];
        return;
    }
    if (_dashboard.sessionPane && [target isDescendantOf:_dashboard.sessionPane]) {
        [self sessionCommand:target];
        return;
    }
    if (target == _dashboard.web || target == _settings || target == _dashboard.files || target == _access) {
        HostPage page = target == _dashboard.web     ? HostPage::Web
                        : target == _settings        ? HostPage::Performance
                        : target == _dashboard.files ? HostPage::Files
                                                     : HostPage::Access;
        [self openSessionPage:page selection:(Action*)target];
        return;
    }
    if ([_dashboard navigateFromController:target])
        return;
    if (target == _dashboard.search || target == _dashboard.find) {
        if (target == _dashboard.find)
            [self nearby:nil];
        [_home makeFirstResponder:_dashboard.search];
        _editingSearch = _dashboard.search.currentEditor != nil;
        return;
    }
    if (target == _dashboard.browse || target == _dashboard.discoverButton) {
        [self browse:target];
        return;
    }
    if (target == _dashboard.refreshButton) {
        [self refresh:nil];
        return;
    }
    const bool canCopy = (_sharing.features & LD_CLIP) && _sharing.clipboard && !_viewing.link;
    if (target == _dashboard.addressButton && canCopy) {
        [self copyIP:nil];
        return;
    }
    for (LDDeviceTile* tile in _dashboard.tiles) {
        if (target == tile.use && !_viewing.link) {
            const auto displayed = [_dashboard displayedDevice:tile.use.tag];
            const auto current = [_dashboard resolveChoice:displayed];
            if (!current.connected() && !current.source.ip.empty()) {
                // A preview never changes the local destination, credentials
                // or focus. Even a trusted selection cannot dial a third PC.
                _dashboard.previewDevice = str(current.source.ip);
                _dashboard.needsLayout = YES;
                [self message:@"已选中设备。发起另一条连接需要在本机操作。" error:NO];
            }
            return;
        }
        if (target == tile.addressCopy && canCopy) {
            [self copyDevice:tile.addressCopy];
            return;
        }
    }
    [self remoteHint];
}
- (NSControl*)homeControlAt:(NSPoint)point {
    for (auto kind : {NSWindowMiniaturizeButton, NSWindowZoomButton, NSWindowCloseButton}) {
        auto button = [_home standardWindowButton:kind];
        if (button && !button.hiddenOrHasHiddenAncestor &&
            NSPointInRect([button convertPoint:point fromView:nil], button.bounds))
            return button;
    }
    auto root = _home.contentView;
    auto hit = [root hitTest:[root.superview convertPoint:point fromView:nil]];
    for (NSView* view = hit; view && view != root; view = view.superview) {
        if ([view isKindOfClass:NSControl.class])
            return (NSControl*)view;
    }
    return nil;
}
// A tagged CGEvent can arrive without a window, or with a stale one
// after the dashboard is restored. Resolve the topmost window before
// delivery and reuse exactly the same allowlist and down/up validation.
- (void)homeButton:(NSControl*)target down:(BOOL)down time:(double)time direct:(BOOL)direct {
    auto before = _homePress;
    _homePress = {};
    if (down)
        _editingSearch = NO;
    if (!target || !target.enabled || target.hiddenOrHasHiddenAncestor)
        return;
    // A directory refresh may have put another device in the same tile.
    std::string ip;
    for (LDDeviceTile* tile in _dashboard.tiles) {
        if (target == tile.use || target == tile.addressCopy) {
            ip = [_dashboard displayedDevice:tile.use.tag].source.ip;
            break;
        }
    }
    if (down) {
        _homePress.control = target;
        _homePress.direct = direct;
        _homePress.session = _sharing.link;
        _homePress.time = time;
        _homePress.ip = std::move(ip);
    } else if (before.direct == direct && before.control == target &&
               before.session.lock() == _sharing.link && before.ip == ip && time >= before.time &&
               time - before.time <= 2) {
        if (direct && target.window == _home && !_home.keyWindow &&
            target != [_home standardWindowButton:NSWindowMiniaturizeButton] &&
            target != [_home standardWindowButton:NSWindowCloseButton] && target != _dashboard.hideHome)
            [self showHome:nil];
        [self homeAction:target];
    }
}
- (void)cancelHomeButtonForSession:(LDSession*)session {
    if (session && _sharing.link && _sharing.link->s == session && _homePress.direct &&
        _homePress.session.lock() == _sharing.link)
        [self resetHomeInput];
}
- (BOOL)routeHomeButton:(BOOL)down
                     at:(NSPoint)point
           windowNumber:(NSInteger)number
                session:(LDSession*)session {
    if (!session || !_sharing.link || _sharing.link->s != session)
        return NO;
    if (![self canUseSharedHome] || ld_stats(session).recovering) {
        [self resetHomeInput];
        return NO;
    }
    NSControl* target = nil;
    NSButton* status = _tray.button;
    if (number > 0 && status.window && status.window.windowNumber == number && status.window.visible) {
        auto local = [status.window convertPointFromScreen:point];
        if (NSPointInRect([status convertPoint:local fromView:nil], status.bounds))
            target = status;
    } else if (number > 0 && number == _home.windowNumber && _home.visible && !_homeHidden &&
               !_home.miniaturized && !_applicationHidden &&
               !(_transferWindow && _transferWindow.parentWindow == _home)) {
        target = [self homeControlAt:[_home convertPointFromScreen:point]];
    }
    if (!target && !_homePress.direct)
        return NO;
    [self homeButton:target down:down time:NSProcessInfo.processInfo.systemUptime direct:YES];
    return target != nil;
}
- (void)handleSharedEvent:(NSEvent*)event {
    if (![self canUseSharedHome]) {
        [self resetHomeInput];
        return;
    }
    // The worker owns this complete press. Previously posted Quartz
    // events may still arrive without a window or from another Luma window.
    if (_homePress.direct)
        return;
    NSButton* status = _tray.button;
    const BOOL tray = status && event.window && event.window == status.window;
    if (!tray && (event.window != _home || _homeHidden || !_home.visible || _home.miniaturized ||
                  _applicationHidden || (_transferWindow && _transferWindow.parentWindow == _home))) {
        [self resetHomeInput];
        return;
    }
    const auto type = event.type;
    if (!tray && _dashboard.sessionPane && type == NSEventTypeKeyDown) {
        if (event.keyCode == kVK_Escape && !event.isARepeat) {
            auto page = (LDSessionPane*)_dashboard.sessionPane;
            [self sessionCommand:page.back];
        }
        return;
    }
    if (type == NSEventTypeKeyDown && !tray && _editingSearch) {
        [_dashboard searchFromController:event];
        _editingSearch = _dashboard.search.currentEditor != nil;
        return;
    }
    auto p = event.locationInWindow;
    if (type == NSEventTypeScrollWheel && !tray && !_dashboard.sessionPane) {
        auto within = [_dashboard convertPoint:p fromView:nil];
        if (event.scrollingDeltaY && within.y > 150 && within.y < NSHeight(_dashboard.bounds) - 70 &&
            within.x >= NSMinX(_dashboard.tabs[0].superview.frame) &&
            (!_lastWheel || event.timestamp - _lastWheel > .25)) {
            _lastWheel = event.timestamp;
            [_dashboard scrollFromController:event.scrollingDeltaY];
        }
        return;
    }
    if (type == NSEventTypeLeftMouseDragged && _homePress.drag && !tray) {
        if (event.timestamp < _homePress.time || event.timestamp - _homePress.time > 30 ||
            (_home.styleMask & NSWindowStyleMaskFullScreen)) {
            [self resetHomeInput];
            return;
        }
        NSPoint here = [_home convertPointToScreen:p];
        auto screen = _home.screen ?: NSScreen.mainScreen;
        NSRect position = _home.frame;
        position.origin.x = here.x - _homePress.anchor.x;
        position.origin.y = here.y - _homePress.anchor.y;
        [_home setFrameOrigin:[_home constrainFrameRect:position toScreen:screen].origin];
        return;
    }
    if (type != NSEventTypeLeftMouseDown && type != NSEventTypeLeftMouseUp)
        return;
    if (ld_stats(_sharing.link->s).recovering) {
        [self resetHomeInput];
        return;
    }
    NSControl* target = nil;
    if (tray) {
        if (NSPointInRect([status convertPoint:p fromView:nil], status.bounds))
            target = status;
    } else {
        target = [self homeControlAt:p];
    }
    BOOL down = type == NSEventTypeLeftMouseDown;
    [self homeButton:target down:down time:event.timestamp direct:NO];
    if (!target && !tray && down && !(_home.styleMask & NSWindowStyleMaskFullScreen) &&
        p.y >= NSMaxY(_home.contentLayoutRect) && p.y < NSHeight(_home.frame) && p.x >= 84 &&
        p.x < NSWidth(_home.frame) - 8) {
        _homePress.drag = true;
        _homePress.time = event.timestamp;
        _homePress.anchor = p;
    }
}
