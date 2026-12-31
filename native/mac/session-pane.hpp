#pragma once
// The local preferences sheet and the in-session inspector share profile indexes.
static NSArray<NSString*>* profileTitles() {
    return @[
        @"1080p  ·  60 FPS  ·  40 Mbps", @"2K (1440p) · 60 FPS  ·  64 Mbps", @"4K  ·  60 FPS  ·  100 Mbps",
        @"1080p  ·  120 FPS  ·  35 Mbps", @"2K (1440p) · 120 FPS  ·  55 Mbps", @"4K  ·  120 FPS  ·  90 Mbps",
        @"720p  ·  30 FPS  ·  5 Mbps"
    ];
}
static NSArray<NSString*>* codecTitles() {
    return @[ @"自动选择", @"H.264  ·  兼容优先", @"HEVC  ·  需两端支持" ];
}

// These views contain only host-session data. They have no access to the vault,
// local approval windows, unrestricted preferences, or the outgoing viewer.
enum class HostPage { Web, Performance, Files, Access, Details };
@interface LDSessionPane : Panel
@property (nonatomic, readonly) HostPage page;
@property (nonatomic, readonly) Action *back, *save, *refresh, *cancel, *details;
@property (nonatomic, strong) LDSessionPane* returnSettings;
@property (nonatomic, readonly) NSTextField* summaryLine;
@property (nonatomic, readonly) std::weak_ptr<luma::Link> session;
- (instancetype)initWithPage:(HostPage)page session:(const luma::Connection&)session owner:(id)owner;
- (void)showLinks:(const std::vector<luma::WebRow>&)rows origin:(NSString*)origin status:(NSString*)status;
- (void)showAccess:(NSString*)policy network:(NSString*)network features:(unsigned)features;
- (void)showTransfer:(const luma::ui::FilePanel&)data clipboard:(NSString*)clipboard;
- (void)showDetails:(LDStats)stats;
- (BOOL)adjust:(NSControl*)target;
- (BOOL)applyDraft;
@end

@implementation LDSessionPane {
    Panel* _body;
    NSTextField* _timing;
    NSArray<NSTextField*>* _values;
    NSArray<Action*>* _arrows;
    NSArray<Action*>* _switches;
    NSProgressIndicator* _progress;
    NSArray<NSNumber*>* _rates;
    NSArray<NSNumber*>* _initial;
    NSInteger _profile, _codec, _rateIndex;
}
static NSArray<NSString*>* sessionSwitches() {
    return @[ @"desktopColor", @"adaptive", @"smoothing", @"mapping" ];
}
static NSArray<NSNumber*>* performancePreferences() {
    NSMutableArray<NSNumber*>* values = [@[
        @([prefs() integerForKey:@"profile"]), @([prefs() integerForKey:@"codec"]),
        @([prefs() integerForKey:@"rate"])
    ] mutableCopy];
    for (NSString* key in sessionSwitches())
        [values addObject:@([prefs() boolForKey:key])];
    return values;
}
- (instancetype)initWithPage:(HostPage)page session:(const luma::Connection&)session owner:(id)owner {
    if (!(self = [super initWithFrame:NSMakeRect(0, 0, 604, 505)]))
        return nil;
    _page = page;
    _session = session;
    self.identifier =
        @[ @"session.web", @"session.settings", @"session.files", @"session.access",
           @"session.details" ][unsigned(page)];
    NSString* title =
        @[ @"浏览器访问", @"性能与键鼠", @"文件与剪贴板", @"访问管理", @"连接性能" ][unsigned(page)];
    label(self, NSMakeRect(0, 20, 240, 37), title, 25, 0x18181b, NSFontWeightMedium);
    _back =
        button(self, NSMakeRect(494, 22, 110, 34), @"设备主页", owner, @selector(sessionCommand:), 0xffffff);
    _back.stroke = 0xe4e4e7;
    _back.symbol = @"chevron.left";
    _back.identifier = @"session.back";
    _back.autoresizingMask = NSViewMinXMargin;
    _summaryLine = label(self, NSMakeRect(0, 61, 604, 22), @"", 12, 0x52525b);
    _summaryLine.autoresizingMask = NSViewWidthSizable;
    _body = card(self, NSMakeRect(0, 96, 604, 338));
    _body.autoresizingMask = NSViewWidthSizable;
    if (page == HostPage::Performance) {
        _details = button(self, NSMakeRect(373, 22, 110, 34), @"连接性能", owner, @selector(sessionCommand:),
                          0xeff6ff, 0x1d4ed8);
        _details.symbol = @"waveform.path.ecg";
        _details.identifier = @"settings.details";
        _details.autoresizingMask = NSViewMinXMargin;
        [self buildPerformance:owner];
    } else if (page == HostPage::Details) {
        _summaryLine.identifier = @"details.summary";
        _values = [self rows:@[ @"当前线路", @"往返延迟", @"帧率", @"视频码率", @"接收端处理" ]];
        _values[0].identifier = @"details.route";
        _values[1].identifier = @"details.rtt";
        _values[2].identifier = @"details.frames";
        _timing = label(self, NSMakeRect(0, 450, 604, 22), @"", 12, 0x52525b);
        _timing.autoresizingMask = NSViewWidthSizable;
    } else if (page == HostPage::Web) {
        _summaryLine.identifier = @"web.status";
        _refresh = button(self, NSMakeRect(502, 451, 102, 34), @"刷新状态", owner, @selector(sessionCommand:),
                          0xeff6ff, 0x1d4ed8);
        _refresh.symbol = @"arrow.clockwise";
        _refresh.identifier = @"web.refresh";
        _refresh.autoresizingMask = NSViewMinXMargin;
        label(self, NSMakeRect(0, 458, 490, 22), @"请在这台 Mac 上创建、复制或更改带密钥的访问链接。", 12,
              0x52525b);
    } else if (page == HostPage::Files) {
        _summaryLine.identifier = @"transfer.status";
        _values = [self rows:@[ @"当前任务", @"文件", @"进度", @"共享剪贴板" ]];
        _progress = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(22, 263, 560, 16)];
        _progress.indeterminate = NO;
        _progress.autoresizingMask = NSViewWidthSizable;
        [_body addSubview:_progress];
        _cancel = button(self, NSMakeRect(502, 451, 102, 34), @"取消传输", owner, @selector(sessionCommand:),
                         0xfef2f2, 0xb91c1c);
        _cancel.autoresizingMask = NSViewMinXMargin;
        _cancel.identifier = @"transfer.cancel";
        label(self, NSMakeRect(0, 458, 490, 22), @"双方开启同步后，在任一端复制或剪切，到另一端直接粘贴。", 12, 0x52525b);
    } else {
        _summaryLine.identifier = @"access.status";
        _values = [self rows:@[ @"无人值守", @"共享入口", @"系统声音", @"双向剪贴板", @"文件传输" ]];
        label(self, NSMakeRect(0, 458, 580, 22), @"更改固定密码、信任设备或共享范围，请在这台 Mac 上操作。",
              12, 0x52525b);
    }
    return self;
}
- (NSArray<NSTextField*>*)rows:(NSArray<NSString*>*)titles {
    NSMutableArray* result = [NSMutableArray array];
    int y = 12;
    for (NSString* name in titles) {
        label(_body, NSMakeRect(22, y + 20, 119, 23), name, 13, 0x52525b);
        auto value = label(_body, NSMakeRect(146, y + 20, 434, 23), @"", 14, 0x18181b, NSFontWeightMedium);
        value.alignment = NSTextAlignmentRight;
        value.autoresizingMask = NSViewWidthSizable;
        [result addObject:value];
        if (result.count < titles.count)
            box(_body, NSMakeRect(22, y + 59, 560, 1), 0xf0f0f1).autoresizingMask = NSViewWidthSizable;
        y += 61;
    }
    return result;
}
- (void)showDetails:(LDStats)s {
    auto link = _session.lock();
    if (!link || _page != HostPage::Details)
        return;
    NSString* route = str(luma::alternateRoute(s));
    if (s.transport == 3)
        route = s.route == 1 ? @"局域网 UDP 直连" : s.route == 3 ? @"公网 UDP 直连" : @"原地址";
    if (!route.length && s.netbird)
        route = s.netbird == 2 ? @"NetBird 中继" : @"NetBird P2P";
    if (!route.length)
        route = @"原地址";
    auto path = [NSMutableString stringWithFormat:@"%@ · %@", str(luma::transportLabel(s.transport)), route];
    if (s.routes)
        [path appendFormat:@"  ·  可用 %u 条  ·  切换 %u 次", s.routes, s.switches];
    _values[0].stringValue = path;
    auto timing = [NSMutableArray<NSString*> array];
    if (s.origin_rtt_us && s.route)
        [timing addObject:[NSString stringWithFormat:@"原地址 %.1f ms", s.origin_rtt_us / 1000.]];
    if (s.route_rtt_us)
        [timing addObject:[NSString stringWithFormat:@"当前 %.1f ms", s.route_rtt_us / 1000.]];
    if (s.rtt_ms)
        [timing addObject:[NSString stringWithFormat:@"%@ %u ms", s.transport == 3 ? @"WebRTC" : @"应用",
                                                     s.rtt_ms]];
    _values[1].stringValue = timing.count ? [timing componentsJoinedByString:@"  ·  "] : @"测量中…";
    _values[2].stringValue =
        [NSString stringWithFormat:@"采集 %u  ·  发送 %u  ·  解码 %u  ·  显示 %u FPS", link->hz.captured,
                                   s.fps, s.viewer_decoded, s.viewer_fps];
    _values[3].stringValue = [NSString
        stringWithFormat:@"当前 %.1f Mbps  ·  目标 %.1f Mbps", s.kbps / 1000., s.target_kbps / 1000.];
    _values[4].stringValue =
        s.viewer_work_us
            ? [NSString stringWithFormat:@"%@ %.1f ms", s.transport == 3 ? @"浏览器解码" : @"收帧到提交显示",
                                         s.viewer_work_us / 1000.]
            : @"暂无耗时数据";
    _timing.stringValue =
        s.transport == 3
            ? @"共享本机  ·  浏览器仅在前台显示画面时回传实时帧率。"
            : [NSString stringWithFormat:
                            @"在途 %u / %u 帧  ·  受限 %u ms  ·  最长发送间隔 %u ms  ·  替换 %u  ·  丢弃 %u",
                            s.pending, s.window, s.blocked_ms, s.gap_ms, link->replaced.load(), s.dropped];
    for (NSTextField* field in _values)
        field.toolTip = field.stringValue;
}
- (void)showAccess:(NSString*)policy network:(NSString*)network features:(unsigned)features {
    _values[0].stringValue = policy;
    _values[1].stringValue = network;
    for (unsigned i = 0; i < 3; ++i)
        _values[2 + i].stringValue =
            features & std::array<unsigned, 3>{LD_AUDIO, LD_CLIP, LD_FILES}[i] ? @"已启用" : @"未启用";
}
- (void)showTransfer:(const luma::ui::FilePanel&)data clipboard:(NSString*)clipboard {
    _summaryLine.stringValue = @"共享本机  ·  已连接";
    _values[0].stringValue = str(data.status());
    auto title = data.title();
    _values[1].stringValue = title.empty() ? @"—" : str(title);
    _values[2].stringValue = str(data.details());
    _values[3].stringValue = clipboard;
    _progress.doubleValue = data.progress();
    _cancel.enabled = data.canCancel();
}
- (void)showLinks:(const std::vector<luma::WebRow>&)rows origin:(NSString*)origin status:(NSString*)status {
    _summaryLine.stringValue = status;
    for (NSView* row in _body.subviews.copy)
        [row removeFromSuperview];
    auto address = label(_body, NSMakeRect(21, 17, 430, 25), origin, 14, 0x18181b, NSFontWeightSemibold);
    address.autoresizingMask = NSViewWidthSizable;
    auto count = label(_body, NSMakeRect(464, 18, 118, 24),
                       [NSString stringWithFormat:@"访问链接   %zu / 8", rows.size()], 12, 0x52525b);
    count.alignment = NSTextAlignmentRight;
    count.autoresizingMask = NSViewMinXMargin;
    box(_body, NSMakeRect(21, 54, 562, 1), 0xe4e4e7).autoresizingMask = NSViewWidthSizable;
    int y = 66;
    for (auto& row : rows) {
        mark(_body, NSMakeRect(21, y, 20, 22), @"link", 14, 0x71717a);
        label(_body, NSMakeRect(52, y + 1, 321, 22), str(row.name), 13).autoresizingMask = NSViewWidthSizable;
        label(_body, NSMakeRect(382, y + 1, 98, 22), row.viewOnly ? @"仅查看" : @"允许控制", 13, 0x52525b)
            .autoresizingMask = NSViewMinXMargin;
        auto state = label(_body, NSMakeRect(485, y + 1, 97, 22), row.enabled ? @"已启用" : @"已停用", 13,
                           row.enabled ? 0x15803d : 0x71717a, NSFontWeightMedium);
        state.autoresizingMask = NSViewMinXMargin;
        state.alignment = NSTextAlignmentRight;
        y += 33;
    }
    if (rows.empty()) {
        auto icon = mark(_body, NSMakeRect(280, 134, 44, 44), @"globe", 36, 0x71717a);
        icon.autoresizingMask = NSViewMinXMargin | NSViewMaxXMargin;
        auto empty = label(_body, NSMakeRect(22, 195, 560, 26), @"暂无可显示的浏览器链接", 15, 0x52525b,
                           NSFontWeightMedium);
        empty.alignment = NSTextAlignmentCenter;
        empty.autoresizingMask = NSViewWidthSizable;
    }
}
- (void)buildPerformance:(id)owner {
    _initial = performancePreferences();
    _profile = std::clamp<NSInteger>(_initial[0].integerValue, 0, profileTitles().count - 1);
    _codec = std::clamp<NSInteger>(_initial[1].integerValue, 0, codecTitles().count - 1);
    NSMutableArray<NSNumber*>* rates =
        [@[ @0, @2, @5, @10, @15, @20, @25, @30, @35, @40, @50, @55, @60, @64, @75, @90, @100, @120, @150 ]
            mutableCopy];
    if (_initial[2].integerValue >= 2 && _initial[2].integerValue <= 150 &&
        ![rates containsObject:_initial[2]]) {
        [rates addObject:_initial[2]];
        [rates sortUsingSelector:@selector(compare:)];
    }
    _rates = rates;
    _rateIndex = [_rates indexOfObject:_initial[2]];
    if (_rateIndex == NSNotFound)
        _rateIndex = 0;
    auto values = [NSMutableArray array];
    auto arrows = [NSMutableArray array];
    for (NSInteger i = 0; i < 3; ++i) {
        NSString* title = @[ @"串流画质", @"视频编码", @"码率上限" ][i];
        NSString* key = @[ @"profile", @"codec", @"rate" ][i];
        CGFloat y = 12 + 45 * i;
        label(_body, NSMakeRect(21, y + 7, 145, 22), title, 13, 0x18181b, NSFontWeightMedium);
        auto value = label(_body, NSMakeRect(271, y + 7, 264, 22), @"", 13);
        value.alignment = NSTextAlignmentCenter;
        value.autoresizingMask = NSViewMinXMargin;
        value.identifier = key;
        [values addObject:value];
        for (int dir : {-1, 1}) {
            BOOL prev = dir < 0;
            auto arrow = button(_body, NSMakeRect(prev ? 226 : 548, y, 34, 32), @"", owner,
                                @selector(sessionCommand:));
            arrow.symbol = prev ? @"chevron.left" : @"chevron.right";
            arrow.autoresizingMask = NSViewMinXMargin;
            arrow.identifier = [key stringByAppendingString:prev ? @".prev" : @".next"];
            arrow.accessibilityLabel = [title stringByAppendingString:prev ? @"上一项" : @"下一项"];
            [arrows addObject:arrow];
        }
    }
    _arrows = arrows;
    _values = values;
    box(_body, NSMakeRect(21, 151, 562, 1), 0xe4e4e7).autoresizingMask = NSViewWidthSizable;
    auto switches = [NSMutableArray array];
    auto titles = @[ @"桌面原色增强", @"自动调节码率", @"运动补帧", @"双向快捷键映射" ];
    auto hints = @[
        @"最高 60 FPS，2K 和 4K 也支持 TCP", @"拥塞时降低码率", @"控制端按 F9 切换",
        @"⌘ ⇄ Ctrl     ⌥ ⇄ Win     ⌃ ⇄ Alt     ·     F7 切换输入法"
    ];
    for (NSUInteger i = 0; i < titles.count; ++i) {
        CGFloat y = 162 + 42 * i;
        label(_body, NSMakeRect(21, y + 7, 135, 22), titles[i], 13, 0x18181b, NSFontWeightMedium);
        label(_body, NSMakeRect(155, y + 8, 344, 21), hints[i], 12, 0x71717a);
        auto item = button(_body, NSMakeRect(507, y, 75, 31), @"", owner, @selector(sessionCommand:));
        item.identifier = sessionSwitches()[i];
        item.autoresizingMask = NSViewMinXMargin;
        item.accessibilityLabel = titles[i];
        item.state = _initial[3 + i].boolValue ? NSControlStateValueOn : NSControlStateValueOff;
        [switches addObject:item];
    }
    _switches = switches;
    _save = button(self, NSMakeRect(499, 451, 105, 34), @"保存设置", owner, @selector(sessionCommand:),
                   0x18181b, 0xffffff);
    _save.autoresizingMask = NSViewMinXMargin;
    _save.identifier = @"settings.save";
    label(self, NSMakeRect(0, 446, 480, 22), @"下次连接生效。2K 和 4K 临时调整远端主屏，断开后恢复。", 12,
          0x52525b);
    label(self, NSMakeRect(0, 468, 480, 22), @"按 Esc 或返回主页会放弃未保存的更改。", 12, 0x71717a);
    [self displayDraft];
}
- (void)displayDraft {
    _values[0].stringValue = profileTitles()[_profile];
    _values[1].stringValue = codecTitles()[_codec];
    _values[2].stringValue =
        _rateIndex ? [NSString stringWithFormat:@"%@ Mbps", _rates[_rateIndex]] : @"跟随画质档位";
    for (Action* item in _switches) {
        bool enabled = item.state == NSControlStateValueOn;
        item.title = enabled ? @"已开启" : @"已关闭";
        item.bg = enabled ? 0xeff6ff : 0xf4f4f5;
        item.fg = enabled ? 0x1d4ed8 : 0x52525b;
        item.accessibilityValue = item.title;
    }
}
- (BOOL)adjust:(NSControl*)target {
    if (_page != HostPage::Performance || ![target isKindOfClass:Action.class])
        return NO;
    NSUInteger i = [_arrows indexOfObjectIdenticalTo:(Action*)target];
    if (i != NSNotFound) {
        NSInteger* value = i < 2 ? &_profile : i < 4 ? &_codec : &_rateIndex;
        NSInteger count = i < 2 ? profileTitles().count : i < 4 ? codecTitles().count : _rates.count;
        *value = (*value + count + (i % 2 ? 1 : -1)) % count;
    } else {
        i = [_switches indexOfObjectIdenticalTo:(Action*)target];
        if (i == NSNotFound)
            return NO;
        _switches[i].state = _switches[i].state ? NSControlStateValueOff : NSControlStateValueOn;
    }
    [self displayDraft];
    return YES;
}
- (BOOL)applyDraft {
    // Do not overwrite a local settings edit made while this page was open.
    if (_page != HostPage::Performance || ![_initial isEqual:performancePreferences()])
        return NO;
    [prefs() setInteger:_profile forKey:@"profile"];
    [prefs() setInteger:_codec forKey:@"codec"];
    [prefs() setInteger:_rates[_rateIndex].integerValue forKey:@"rate"];
    for (NSUInteger i = 0; i < _switches.count; ++i)
        [prefs() setBool:_switches[i].state != 0 forKey:sessionSwitches()[i]];
    return YES;
}
@end
