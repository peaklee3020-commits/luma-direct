static NSView* sessionItem(NSView* parent, NSString* identifier) {
    if (parent.hidden)
        return nil;
    if ([parent.identifier isEqual:identifier])
        return parent;
    for (NSView* view in parent.subviews) {
        if (auto item = sessionItem(view, identifier))
            return item;
    }
    return nil;
}
// Exercise the controller's hit testing with the real dashboard, while
// keeping events inside this isolated fixture (never post to the OS).
void dashboardInput(LDHome* d, NSWindow* viewer, LDSession* otherSession) {
    assert(root.ldShown && !root.attachedSheet && !root.isVisible && !root.ldMinimized);
    WaitingState before;
    auto original = root.contentView;
    const auto screen = [original bounds];
    auto home = [[LDVisibleFixtureHome alloc] initWithContentRect:screen
                                                        styleMask:root.styleMask
                                                          backing:NSBackingStoreBuffered
                                                            defer:NO];
    home.releasedWhenClosed = NO;
    home.delegate = app;
    root.contentView = nil;
    home.contentView = original;
    [app setValue:home forKey:@"home"];
    [home ldMarkShown:nil];
    [original layoutSubtreeIfNeeded];
    auto previousDelegate = NSApp.delegate;
    NSApp.delegate = app;
    auto send = [&](NSView* item, NSEventType type, double timestamp) {
        assert(item.window == home && !item.hiddenOrHasHiddenAncestor);
        auto p = [item convertPoint:NSMakePoint(NSMidX(item.bounds), NSMidY(item.bounds)) toView:nil];
        auto e = [NSEvent mouseEventWithType:type
                                    location:p
                               modifierFlags:0
                                   timestamp:timestamp
                                windowNumber:home.windowNumber
                                     context:nil
                                 eventNumber:1
                                  clickCount:1
                                    pressure:1];
        assert(e.window == home);
        // Call the application dispatcher directly. Never post to the OS.
        CGEventRef raw = CGEventCreateCopy(e.CGEvent);
        assert(raw);
        // A hidden window can have a different window-server origin than
        // AppKit knows about. Calibrate this in-memory conversion and verify
        // the round trip before dispatch. Never post it to WindowServer.
        auto projected = [NSEvent eventWithCGEvent:raw].locationInWindow;
        auto global = CGEventGetLocation(raw);
        CGEventSetLocation(raw, CGPointMake(global.x + p.x - projected.x, global.y - p.y + projected.y));
        CGEventSetIntegerValueField(raw, kCGEventSourceUserData, luma::remoteInputTag);
        auto tagged = [NSEvent eventWithCGEvent:raw];
        assert(luma::fromRemote(tagged) && tagged.window == home);
        assert(hypot(tagged.locationInWindow.x - p.x, tagged.locationInWindow.y - p.y) < 1.0);
        [NSApp sendEvent:tagged];
        CFRelease(raw);
    };
    auto click = [&](NSView* item) {
        send(item, NSEventTypeLeftMouseDown, 10);
        send(item, NSEventTypeLeftMouseUp, 10.1);
        [original layoutSubtreeIfNeeded];
    };
    click(d.tabs[2]);
    assert(d.tabs[2].bg == 0xffffff && d.tabs[0].bg != 0xffffff && !d.tiles[0].hidden);
    click(d.tabs[0]);
    assert(d.tabs[0].bg == 0xffffff);
    send(d.tabs[2], NSEventTypeLeftMouseDown, 11);
    send(d.tabs[1], NSEventTypeLeftMouseUp, 11.1);
    send(d.tabs[2], NSEventTypeLeftMouseUp, 11.2);
    assert(d.tabs[0].bg == 0xffffff);
    send(d.tabs[2], NSEventTypeLeftMouseDown, 12);
    send(d.tabs[2], NSEventTypeLeftMouseUp, 62);
    assert(d.tabs[0].bg == 0xffffff);
    click(d.search);
    auto type = [&](NSString* characters, unsigned code, NSUInteger flags = 0) {
        auto e = [NSEvent keyEventWithType:NSEventTypeKeyDown
                                  location:NSZeroPoint
                             modifierFlags:flags
                                 timestamp:22
                              windowNumber:home.windowNumber
                                   context:nil
                                characters:characters
               charactersIgnoringModifiers:characters
                                 isARepeat:NO
                                   keyCode:code];
        [app handleSharedEvent:e];
        [original layoutSubtreeIfNeeded];
    };
    type(@"1", kVK_ANSI_1);
    type(@"2", kVK_ANSI_2);
    type(@"x", kVK_ANSI_X, NSEventModifierFlagCommand);
    assert([d.search.stringValue isEqual:@"12"]);
    type(@"", kVK_Delete);
    assert([d.search.stringValue isEqual:@"1"]);
    type(@"", kVK_Escape);
    assert(!d.search.stringValue.length);
    type(@"x", kVK_ANSI_X);
    assert(!d.search.stringValue.length);
    auto prior = fixtureCalls.load();
    const auto saved = [prefs() integerForKey:@"profile"];
    const auto mapped = [prefs() boolForKey:@"mapping"];
    auto refreshes = fixtureRefreshes;
    auto pane = [&](NSString* name) { return sessionItem(d, name); };
    {
        // A foreground application need not have an AppKit event with a
        // populated window. Test the pre-delivery route in the background.
        assert([app respondsToSelector:@selector(routeHomeButton:at:windowNumber:session:)]);
        id<LDSharedEvents> router = (id<LDSharedEvents>)app;
        auto edge = [&](NSView* item, BOOL down, NSInteger number, LDSession* session) {
            auto local = [item convertPoint:NSMakePoint(NSMidX(item.bounds), NSMidY(item.bounds)) toView:nil];
            auto point = [home convertPointToScreen:local];
            return [router routeHomeButton:down at:point windowNumber:number session:session];
        };
        const auto number = home.windowNumber;
        assert(fixtureHost && number > 0);
        auto press = [&](NSView* item) {
            assert(edge(item, YES, number, fixtureHost));
            assert(edge(item, NO, number, fixtureHost));
            [original layoutSubtreeIfNeeded];
        };
        assert(!edge(d.web, YES, 0, fixtureHost));
        assert(!edge(d.web, YES, number, nullptr));
        assert(otherSession && otherSession != fixtureHost && !edge(d.web, YES, number, otherSession));
        assert(!d.sessionPane);
        assert(edge(d.web, YES, number, fixtureHost));
        edge(d.web, NO, 0, fixtureHost);
        assert(!d.sessionPane);
        assert(edge(d.web, YES, number, fixtureHost));
        edge(d.settings, NO, number, fixtureHost);
        assert(!d.sessionPane);
        press(d.web);
        assert(pane(@"session.web") && !home.attachedSheet);
        press(d.settings);
        assert(pane(@"session.settings"));
        auto draft = d.sessionPane;
        press(pane(@"settings.details"));
        assert(!home.attachedSheet && pane(@"session.details") && pane(@"details.route"));
        auto inspector = (LDSessionPane*)d.sessionPane;
        LDStats report{};
        report.transport = 3;
        report.route = 3;
        report.routes = 2;
        report.switches = 1;
        report.origin_rtt_us = 41000;
        report.route_rtt_us = 12500;
        report.viewer_fps = 57;
        report.viewer_decoded = 58;
        [inspector showDetails:report];
        auto metric = [&](NSString* key) { return ((NSTextField*)pane(key)).stringValue; };
        assert([metric(@"details.route") containsString:@"公网 UDP 直连"]);
        assert([metric(@"details.rtt") containsString:@"当前 12.5 ms"]);
        assert([metric(@"details.frames") containsString:@"显示 57 FPS"]);
        report.route = 0;
        report.routes = 1;
        report.route_rtt_us = 0;
        [inspector showDetails:report];
        assert([metric(@"details.route") containsString:@"原地址"]);
        assert(![metric(@"details.rtt") containsString:@"12.5"]);
        press(pane(@"session.back"));
        assert(d.sessionPane == draft);
        press(pane(@"settings.details"));
        press(d.web);
        assert(pane(@"session.web") && !home.attachedSheet);
        press(d.settings);
        press(pane(@"settings.details"));
        press([home standardWindowButton:NSWindowMiniaturizeButton]);
        assert(home.ldMinimized && viewer.ldShown && !home.attachedSheet);
        [app showHome:nil];
        [original layoutSubtreeIfNeeded];
        puts("PASS shared statistics leave remote tabs and minimize active and retain the settings draft");
        press(d.files);
        assert(pane(@"session.files"));
        press(pane(@"session.back"));
        assert(!d.sessionPane);
        for (NSControl* item in @[d.host,d.connect,d.showViewer]) {
            press(item);
            assert(!home.attachedSheet && fixtureCalls.load()==prior && viewer.ldShown);
        }
        press([home standardWindowButton:NSWindowMiniaturizeButton]);
        assert(home.ldMinimized && viewer.ldShown);
        [app showHome:nil];
        assert(home.ldShown && !home.ldNativeVisible);
        // Project browser coordinates through the same normalized LD_MOVE,
        // worker press owner and top-window router as the live input path.
        // No mouse event is posted, and no actual window list is queried.
        luma::HomeButtonPair pair;
        auto route = [&](NSView* item, bool down, NSInteger front) {
            auto local = [item convertPoint:NSMakePoint(NSMidX(item.bounds), NSMidY(item.bounds)) toView:nil];
            fixtureTopWindow = front;
            fixtureExpectedPoint = [home convertPointToScreen:local];
            auto unit = [](CGFloat n, CGFloat size) { return int(std::lround(n / size * 65535)); };
            auto q = luma::screens::point(fixturePrimary, unit(fixtureExpectedPoint.x * 2, 3840),
                                          unit((1080 - fixtureExpectedPoint.y) * 2, 2160));
            return pair.consume(down, [&] { return luma::routeHomeButton(fixtureHost, down, q); });
        };
        // An external down always gets its corresponding external up, even
        // if the dashboard becomes topmost during the press.
        auto checked = fixtureHitQueries;
        assert(!route(d.web, true, viewer.windowNumber));
        assert(!route(d.web, false, number));
        assert(fixtureHitQueries == checked + 1 && !d.sessionPane);
        assert(route(d.web, true, number));
        assert(route(d.web, false, viewer.windowNumber));
        assert(!d.sessionPane);
        // Reset a press when switching displays. Neither a late release
        // nor cancellation by a different session may act on the dashboard.
        assert(route(d.web, true, number));
        assert(pair.reset() && !pair.reset());
        luma::cancelHomeButton(fixtureHost);
        assert(!route(d.web, false, number));
        assert(edge(d.web, NO, number, fixtureHost));
        assert(!d.sessionPane);
        // The screen revision may also change while an owned release waits
        // for the main queue. By then consume() already cleared its owner.
        assert(route(d.web, true, number));
        assert(pair.consume(false, [&] {
            luma::cancelHomeButton(fixtureHost);
            return false;
        }));
        assert(!pair.reset() && edge(d.web, NO, number, fixtureHost) && !d.sessionPane);
        checked = fixtureHitQueries;
        assert(route(d.web, true, number));
        luma::cancelHomeButton(otherSession);
        assert(route(d.web, true, number));
        // Earlier tagged events for the outgoing viewer must not clear
        // this incoming press. Dispatch only to the in-memory receiver.
        for (auto type : {NSEventTypeMouseMoved, NSEventTypeLeftMouseUp}) {
            auto queued = [NSEvent mouseEventWithType:type
                                             location:NSZeroPoint
                                        modifierFlags:0
                                            timestamp:31
                                         windowNumber:viewer.windowNumber
                                              context:nil
                                          eventNumber:1
                                           clickCount:0
                                             pressure:0];
            assert(queued.window == viewer);
            [app handleSharedEvent:queued];
        }
        assert(route(d.web, false, number));
        assert(!route(d.web, false, number));
        assert(fixtureHitQueries == checked + 2 && pane(@"session.web"));
        [original layoutSubtreeIfNeeded];
        auto yellow = [home standardWindowButton:NSWindowMiniaturizeButton];
        assert(route(yellow, true, number) && route(yellow, false, number));
        assert(home.ldMinimized && viewer.ldShown);
        assert(!route(d.settings, true, number));
        assert(!route(d.settings, false, number) && pane(@"session.web"));
        [app showHome:nil];
        assert(route(d.settings, true, number) && route(d.settings, false, number));
        assert(pane(@"session.settings") && home.ldShown && !home.ldNativeVisible);
        [original layoutSubtreeIfNeeded];
        press(pane(@"session.back"));
        // Secondary displays can be left of or above the primary. Their
        // normalized coordinates still flip about the primary's height.
        auto q = luma::screens::point(CGRectMake(-1440, -900, 1440, 900), 65535, 0);
        assert(NSEqualPoints(luma::appKitPoint(q, 1080), NSMakePoint(-1, 1980)));
        before.unchanged();
        puts("PASS Mac paired clicks, 4K HiDPI coordinates, occlusion, stale events, reset and restore");
        puts("PASS macOS WebRTC and native dashboard press pairs, occlusion, other sessions, restricted actions and minimize");
    }
    click(d.web);
    assert(pane(@"session.web") && !home.attachedSheet && d.search.hiddenOrHasHiddenAncestor);
    assert(pane(@"web.status") && pane(@"web.refresh"));
    click(pane(@"web.refresh"));
    assert(pane(@"session.web") && viewer.ldShown);
    click(d.files);
    assert(pane(@"session.files") && !pane(@"session.web") && pane(@"transfer.status"));
    click(d.access);
    assert(pane(@"session.access") && !pane(@"session.files") && pane(@"access.status"));
    click(d.settings);
    assert(pane(@"session.settings") && !pane(@"session.access") && !home.attachedSheet);
    auto next = pane(@"profile.next");
    auto save = pane(@"settings.save");
    assert(next && save && pane(@"mapping"));
    send(next, NSEventTypeLeftMouseUp, 12.);
    send(next, NSEventTypeLeftMouseDown, 13.);
    send(save, NSEventTypeLeftMouseUp, 13.1);
    assert(pane(@"session.settings") && [prefs() integerForKey:@"profile"] == saved);
    click(next);
    click(pane(@"mapping"));
    assert([prefs() integerForKey:@"profile"] == saved && [prefs() boolForKey:@"mapping"] == mapped);
    click(pane(@"session.back"));
    assert(!pane(@"session.settings") && !d.search.hiddenOrHasHiddenAncestor &&
           [prefs() integerForKey:@"profile"] == saved && [prefs() boolForKey:@"mapping"] == mapped);
    click(d.settings);
    click(pane(@"profile.next"));
    click(pane(@"settings.save"));
    assert(!pane(@"session.settings") && [prefs() integerForKey:@"profile"] == (saved + 1) % 7);
    click(d.settings);
    click(pane(@"profile.prev"));
    click(pane(@"settings.save"));
    assert([prefs() integerForKey:@"profile"] == saved);
    const auto originalPrefs = performancePreferences();
    const auto initialFlags = [app sessionFlags];
    id localRate = [prefs() objectForKey:@"rate"];
    auto otherRate = originalPrefs[2].integerValue == 29 ? 31 : 29;
    click(d.settings);
    click(pane(@"mapping"));
    assert(((NSButton*)pane(@"mapping")).state != mapped);
    // The local owner has edited the same preferences in another panel.
    // A controller cannot overwrite that edit with its older draft.
    [prefs() setInteger:otherRate forKey:@"rate"];
    click(pane(@"settings.save"));
    assert(!d.sessionPane && [prefs() integerForKey:@"rate"] == otherRate &&
           [prefs() boolForKey:@"mapping"] == mapped);
    click(d.settings);
    assert([((NSTextField*)pane(@"rate")).stringValue integerValue] == otherRate);
    click(pane(@"rate.next"));
    click(pane(@"codec.next"));
    for (NSString* key in sessionSwitches())
        click(pane(key));
    click(pane(@"settings.save"));
    auto edited = performancePreferences();
    assert(edited[1].integerValue == (originalPrefs[1].integerValue + 1) % 3);
    assert(edited[2].integerValue > otherRate && edited[2].integerValue <= 150);
    for (NSUInteger i = 3; i < edited.count; ++i)
        assert(edited[i].boolValue != originalPrefs[i].boolValue);
    assert(([app sessionFlags] ^ initialFlags) == (LD_MAP | LD_ADAPTIVE | LD_SHARP));
    assert(viewer.ldShown && fixtureRefreshes == refreshes && fixtureCalls == prior);
    if (localRate)
        [prefs() setObject:localRate forKey:@"rate"];
    else
        [prefs() removeObjectForKey:@"rate"];
    click(d.settings);
    click(pane(@"codec.prev"));
    for (NSString* key in sessionSwitches())
        click(pane(key));
    click(pane(@"settings.save"));
    assert([performancePreferences() isEqual:originalPrefs] && [app sessionFlags] == initialFlags);
    puts("PASS Mac performance edits preserve local changes, custom rates, sharing permissions and both "
         "routes");
    click(d.web);
    type(@"", kVK_Escape);
    assert(!pane(@"session.web") && !home.attachedSheet && !root.attachedSheet);
    assert(fixtureRefreshes == refreshes && viewer.ldShown);
    before.unchanged();
    puts("PASS authenticated host web, files, access and performance pages, draft/save and Escape");
    // An owner opening a local web sheet must not expose local-only controls
    // to the controller, even under the identical sidebar heading.
    [app web:nil];
    auto localSheet = home.attachedSheet;
    assert(localSheet && browserPanel(localSheet.contentView));
    click(d.settings);
    click(d.web);
    assert(!d.sessionPane && home.attachedSheet == localSheet);
    [home endSheet:localSheet returnCode:NSModalResponseCancel];
    assert(!home.attachedSheet && !d.sessionPane);
    [home setContentSize:NSMakeSize(860, 540)];
    [d layoutSubtreeIfNeeded];
    click(d.settings);
    click(pane(@"profile.next"));
    click(pane(@"codec.next"));
    click(pane(@"rate.next"));
    auto pendingSave = (NSControl*)pane(@"settings.save");
    send(pendingSave, NSEventTypeLeftMouseDown, 20.);
    simulatedStatus = LD_RECONNECTING;
    until([] { return !simulatedStatus; }, "in-session settings reconnect");
    assert(!d.sessionPane && !pendingSave.window);
    click(d.web);
    assert(!d.sessionPane);
    simulatedStatus = LD_RESUMED;
    until([] { return !simulatedStatus; }, "in-session settings resume");
    [app sessionCommand:pendingSave];
    click(d.settings);
    send(pane(@"settings.save"), NSEventTypeLeftMouseUp, 20.1);
    assert(pane(@"session.settings") && [prefs() integerForKey:@"profile"] == saved);
    click(pane(@"session.back"));
    [home setContentSize:screen.size];
    [d layoutSubtreeIfNeeded];
    assert(!d.sessionPane && fixtureRefreshes == refreshes && viewer.ldShown);
    before.unchanged();
    puts("PASS tagged application dispatch, local-only sheet, compact layout, stale save and reconnect");
    auto responder = home.firstResponder;
    luma::ime::notify("unchanged");
    assert([d.status.stringValue containsString:@"未切换"] && home.firstResponder == responder);
    luma::ime::notify("no-alternative");
    assert([d.status.stringValue containsString:@"输入源"]);
    luma::ime::notify("changed");
    assert([d.status.stringValue containsString:@"已切换"] && !home.attachedSheet);
    auto last = d.status.stringValue;
    luma::ime::notify("unexpected");
    assert([d.status.stringValue isEqual:last]);
    assert(home.firstResponder == responder && viewer.ldShown && !home.ldNativeVisible);
    before.unchanged();
    puts("PASS Mac input source result feedback, no focus changes or dialogs");
    for (NSView* blocked in @[ d.host, d.connect, d.showViewer ]) {
        click(blocked);
        assert(!home.attachedSheet && !root.attachedSheet && fixtureCalls.load() == prior &&
               [d.status.stringValue containsString:@"本机"]);
    }
    click([home standardWindowButton:NSWindowZoomButton]);
    assert(home.zoomCount == 1 && home.ldShown);
    click(d.hideHome);
    assert(!home.ldShown && !home.ldNativeVisible && viewer.ldShown);
    [app showHome:nil];
    assert(home.ldShown);
    click([home standardWindowButton:NSWindowCloseButton]);
    assert(!home.ldShown && viewer.ldShown);
    [app showHome:nil];
    assert(home.ldShown && !home.ldNativeVisible);
    home.delegate = nil;
    home.contentView = nil;
    NSApp.delegate = previousDelegate;
    root.contentView = original;
    [app setValue:root forKey:@"home"];
    [home ldMarkHidden:nil];
    [root.contentView layoutSubtreeIfNeeded];
    before.unchanged();
    puts("PASS host window input filters, constrained search, red close, inline minimize, local-only actions "
         "and isolation");
}
