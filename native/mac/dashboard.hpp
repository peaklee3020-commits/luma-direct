#pragma once
// AppKit dashboard. The view owns presentation and paging only. The app
// remains the sole owner of access policy, credentials and network sessions.
static Panel* card(NSView* parent, NSRect frame, unsigned fill = 0xffffff, CGFloat radius = 12) {
    auto p = box(parent, frame, fill, radius);
    p.layer.borderColor = hex(0xe4e4e7).CGColor;
    p.layer.borderWidth = 1;
    return p;
}
static NSImageView* mark(NSView* parent, NSRect frame, NSString* symbol, CGFloat size = 17,
                         unsigned color = 0x18181b) {
    auto image = [[NSImageView alloc] initWithFrame:frame];
    image.image = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:nil];
    image.symbolConfiguration =
        [NSImageSymbolConfiguration configurationWithPointSize:size weight:NSFontWeightMedium];
    image.contentTintColor = hex(color);
    [parent addSubview:image];
    return image;
}
static Action* navItem(NSView* parent, NSString* symbol, NSString* title, id target, SEL selector,
                       BOOL on = NO) {
    auto b = button(parent, NSMakeRect(0, 0, 190, 38), title, target, selector, on ? 0xffffff : 0xf4f4f5,
                    on ? 0x18181b : 0x52525b);
    b.leftAligned = YES;
    b.symbol = symbol;
    b.stroke = on ? 0xe4e4e7 : 0;
    b.font = [NSFont systemFontOfSize:14 weight:on ? NSFontWeightSemibold : NSFontWeightMedium];
    return b;
}
@interface LDDeviceTile : Panel
@property (nonatomic, strong) Action *use, *addressCopy;
- (instancetype)initWithParent:(NSView*)parent index:(NSInteger)index owner:(id)owner;
- (void)present:(const luma::ui::Device&)row selected:(BOOL)selected connected:(BOOL)connected;
@end
@implementation LDDeviceTile {
    Panel *_iconFrame, *_dot, *_divider, *_badgeFrame;
    NSImageView* _icon;
    NSTextField *_name, *_ip, *_detail, *_badge;
}
- (instancetype)initWithParent:(NSView*)parent index:(NSInteger)index owner:(id)owner {
    if (!(self = [super initWithFrame:NSMakeRect(0, 0, 345, 145)]))
        return nil;
    self.wantsLayer = YES;
    self.layer.cornerRadius = 12;
    self.layer.borderWidth = 1;
    self.layer.borderColor = hex(0xe4e4e7).CGColor;
    self.layer.backgroundColor = hex(0xffffff).CGColor;
    [parent addSubview:self];
    _iconFrame = box(self, NSMakeRect(20, 21, 40, 40), 0xefeff1, 10);
    _icon = mark(_iconFrame, _iconFrame.bounds, @"desktopcomputer", 18);
    _name = label(self, NSZeroRect, @"", 15, 0x18181b, NSFontWeightSemibold);
    _dot = box(self, NSZeroRect, 0x15803d, 4);
    _ip = label(self, NSZeroRect, @"", 13, 0x52525b);
    _ip.font = [NSFont monospacedSystemFontOfSize:13 weight:NSFontWeightRegular];
    _ip.selectable = YES;
    _detail = label(self, NSZeroRect, @"", 12, 0x52525b);
    _badgeFrame = box(self, NSZeroRect, 0xeff6ff, 11);
    _badge = label(_badgeFrame, NSZeroRect, @"", 12, 0x1d4ed8, NSFontWeightMedium);
    _badge.alignment = NSTextAlignmentCenter;
    _divider = box(self, NSZeroRect, 0xe4e4e7);
    _addressCopy = button(self, NSZeroRect, @"复制", owner, @selector(copyDevice:), 0, 0x52525b);
    _addressCopy.tag = index;
    _use = button(self, NSZeroRect, @"选择", owner, @selector(selectDevice:), 0x18181b, 0xffffff);
    _use.tag = index;
    return self;
}
- (void)present:(const luma::ui::Device&)row selected:(BOOL)selected connected:(BOOL)connected {
    const auto& s = row.source;
    const bool live = row.live();
    _name.stringValue = str(s.label);
    _ip.stringValue = str(s.ip);
    connected |= row.connected();
    _use.hidden = connected;
    _detail.stringValue = connected ? (row.incoming && row.outgoing ? @"已连接 · 双向"
                                       : row.incoming               ? @"已连接 · 共享本机"
                                                                    : @"已连接 · 远程桌面")
                                    : str(row.status());
    if (connected)
        selected = YES;
    _detail.textColor = hex(connected ? 0x1d4ed8 : live ? 0x15803d : 0x52525b);
    _badge.stringValue = str(s.provider);
    _dot.hidden = !live;
    _icon.image = [NSImage imageWithSystemSymbolName:row.trusted                ? @"checkmark.shield"
                                                     : s.overlay                ? @"network"
                                                     : s.platform == LD_MAC     ? @"laptopcomputer"
                                                     : s.platform == LD_WINDOWS ? @"desktopcomputer"
                                                                                : @"clock"
                            accessibilityDescription:nil];
    _badgeFrame.layer.backgroundColor = hex(live ? 0xeff6ff : 0xf4f4f5).CGColor;
    _badge.textColor = hex(live ? 0x1d4ed8 : 0x52525b);
    _use.title = row.trusted ? @"直连" : selected ? @"已选择" : @"选择";
    _use.bg = selected ? 0x1d4ed8 : 0x18181b;
    self.layer.borderColor = hex(selected ? 0x93c5fd : 0xe4e4e7).CGColor;
    NSString* hint = row.incoming && row.outgoing ? @"双方已连接。"
                     : row.incoming               ? @"正在访问本机。"
                     : connected                  ? @"当前远程桌面"
                     : live                       ? @"Luma Direct 共享服务已响应。"
                     : s.checking                 ? @"正在检测共享服务，可直接尝试连接。"
                     : s.checked                  ? @"未收到共享服务响应，仍可选择地址尝试直连。"
                                                  : @"尚未检测共享服务，仍可选择地址尝试直连。";
    self.toolTip = [NSString
        stringWithFormat:@"%@ · %@ · %@。%@", str(s.label), _ip.stringValue, _detail.stringValue, hint];
    _use.toolTip = row.trusted ? @"使用已保存的凭据直连" : @"填入地址，在上方验证后直连";
    _use.accessibilityLabel = [(row.trusted ? @"直连 " : @"选择 ") stringByAppendingString:_ip.stringValue];
    _addressCopy.accessibilityLabel = [@"复制地址 " stringByAppendingString:_ip.stringValue];
    self.needsLayout = YES;
}
- (void)layout {
    [super layout];
    CGFloat w = NSWidth(self.bounds), h = NSHeight(self.bounds);
    CGFloat margin = w < 340 ? 14 : 21;
    CGFloat t = round((h - 53 - 40) / 2);
    _iconFrame.frame = NSMakeRect(margin, t, 40, 40);
    CGFloat x = margin + 52, badgeWidth = MAX(58, ceil(_badge.intrinsicContentSize.width) + 19);
    CGFloat nx = w - margin - badgeWidth;
    _name.frame = NSMakeRect(x, t - 3, MAX(45, nx - x - 23), 22);
    _dot.frame = NSMakeRect(MIN(nx - 16, x + ceil(_name.intrinsicContentSize.width) + 9), t + 5, 8, 8);
    _ip.frame = NSMakeRect(x, t + 20, w - x - margin, 21);
    _badgeFrame.frame = NSMakeRect(nx, t - 1, badgeWidth, 22);
    _badge.frame = NSMakeRect(1, 2, badgeWidth - 2, 20);
    _divider.frame = NSMakeRect(margin, h - 53, w - margin * 2, 1);
    _detail.frame = NSMakeRect(margin, h - 35, w - margin * 2 - (_use.hidden ? 54 : 124), 19);
    _addressCopy.frame = NSMakeRect(w - margin - (_use.hidden ? 48 : 120), h - 41, 48, 29);
    _use.frame = NSMakeRect(w - margin - 66, h - 41, 66, 29);
}
@end

@interface LDHome : Panel <NSSearchFieldDelegate>
@property (nonatomic, strong) NSComboBox* peer;
@property (nonatomic, strong) NSSegmentedControl* validation;
@property (nonatomic, strong) NSTextField* methodNote;
@property (nonatomic, strong) NSTextField *code, *status, *pin, *mode, *feedback, *outbound;
@property (nonatomic, strong) NSPopUpButton *addresses, *method;
@property (nonatomic, strong) NSButton *request, *visible, *viewOnly, *automatic;
@property (nonatomic, strong) Action *find, *browse, *connect, *host, *settings, *pinCopy, *access,
    *restoreAuto, *files, *web, *showViewer, *hideHome;
@property (nonatomic, strong) NSMutableArray<LDDeviceTile*>* tiles;
@property (nonatomic, strong) NSSearchField* search;
@property (nonatomic, copy) NSString* previewDevice;
@property (nonatomic, readonly) Action *addressButton, *refreshButton, *discoverButton;
@property (nonatomic, readonly) Action* updateButton;
@property (nonatomic, readonly) Panel* sessionPane;
- (void)showSessionPane:(Panel*)pane selection:(Action*)selection;
- (BOOL)navigateFromController:(NSControl*)control;
- (void)scrollFromController:(CGFloat)delta;
- (void)searchFromController:(NSEvent*)event;
@property (nonatomic, strong) NSMutableArray<Action*>* tabs;
- (void)setIncoming:(const std::string&)incoming outgoing:(const std::string&)outgoing;
- (instancetype)initWithFrame:(NSRect)frame owner:(id)owner;
- (void)reload:(const std::vector<luma::LanItem>&)rows
        recent:(const std::vector<std::string>&)history
         trust:(const std::vector<std::string>&)peers;
- (luma::ui::Device)displayedDevice:(NSInteger)slot;
- (luma::ui::Device)resolveChoice:(const luma::ui::Device&)choice;
- (void)syncConnecting:(BOOL)connecting hosting:(BOOL)hosting live:(BOOL)live discovering:(BOOL)discovering;
@end

@implementation LDHome {
    Panel *_sidebar, *_logo, *_identity, *_line, *_form, *_strip, *_empty, *_divider, *_hostLight,
        *_devicePage;
    NSTextField *_brand, *_ownerName, *_temporary, *_heading, *_emptyTitle, *_emptyDetail, *_pages,
        *_unlock;
    Action *_homeButton, *_copyIP, *_refresh, *_next, *_prev, *_discover;
    NSTextField* _connectedPeer;
    NSImageView *_emptyMark, *_shield;
    luma::ui::Directory _directory;
    std::array<luma::ui::Device, luma::ui::maxTiles> _displayed;
    BOOL _connecting, _discovering;
}
- (instancetype)initWithFrame:(NSRect)frame owner:(id)owner {
    if (!(self = [super initWithFrame:frame]))
        return nil;
    self.fill = hex(0xfafafa);
    _sidebar = box(self, NSZeroRect, 0xf4f4f5);
    _divider = box(self, NSZeroRect, 0xe4e4e7);
    _logo = box(_sidebar, NSMakeRect(16, 18, 30, 30), 0x18181b, 10);
    mark(_logo, _logo.bounds, @"display", 15, 0xffffff);
    _brand = label(_sidebar, NSMakeRect(54, 22, 92, 24), @"Luma Direct", 14, 0x18181b, NSFontWeightBold);
    _updateButton = button(_sidebar, NSZeroRect, @"检查更新", owner, @selector(updates:), 0xe9e9ed, 0x52525b);
    _updateButton.font = [NSFont systemFontOfSize:11 weight:NSFontWeightMedium];
    _updateButton.toolTip = [@"当前版本 " stringByAppendingString:str(luma::updates::currentVersion)];
    _homeButton = navItem(_sidebar, @"desktopcomputer", @"设备主页", self, @selector(resetSearch:), YES);
    _files = navItem(_sidebar, @"folder", @"文件与剪贴板", owner, @selector(files:));
    _web = navItem(_sidebar, @"globe", @"浏览器访问", owner, @selector(web:));
    _access = navItem(_sidebar, @"lock.shield", @"访问管理", owner, @selector(access:));
    _settings = navItem(_sidebar, @"slider.horizontal.3", @"性能与键鼠", owner, @selector(settings:));
    _settings.toolTip = @"连接设置、画质、帧率与快捷键";
    _identity = card(_sidebar, NSZeroRect);
    _ownerName =
        label(_identity, NSMakeRect(14, 15, 128, 24), @"共享本机", 15, 0x18181b, NSFontWeightSemibold);
    _hostLight = box(_identity, NSMakeRect(89, 22, 8, 8), 0xa1a1aa, 4);
    _refresh = button(_identity, NSZeroRect, @"", owner, @selector(refresh:), 0, 0x52525b);
    _refresh.symbol = @"arrow.clockwise";
    _refresh.toolTip = _refresh.accessibilityLabel = @"刷新本机地址";
    _addresses = popup(_identity, NSZeroRect, @[]);
    _addresses.font = [NSFont systemFontOfSize:12];
    _addresses.toolTip = @"选择本机的局域网或 VPN 地址";
    _copyIP = button(_identity, NSZeroRect, @"", owner, @selector(copyIP:), 0, 0x52525b);
    _copyIP.symbol = @"doc.on.doc";
    _copyIP.toolTip = _copyIP.accessibilityLabel = @"复制本机地址";
    _temporary = label(_identity, NSMakeRect(14, 91, 155, 20), @"本机临时配对码", 12, 0x52525b);
    _pin = label(_identity, NSMakeRect(14, 113, 130, 32), @"•••• ••••", 19);
    _pin.font = [NSFont monospacedSystemFontOfSize:19 weight:NSFontWeightSemibold];
    _pinCopy = button(_identity, NSZeroRect, @"复制", owner, @selector(copyPIN:), 0, 0x18181b);
    _pinCopy.enabled = NO;
    _hideHome = button(_identity, NSZeroRect, @"最小化", owner, @selector(hideHome:), 0xf4f4f5, 0x18181b);
    _hideHome.accessibilityLabel = @"最小化设备主页";
    _hideHome.toolTip = @"收起到菜单栏 Luma，保持当前连接。";
    _hideHome.symbol = @"minus";
    _hideHome.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
    _viewOnly =
        check(_identity, NSMakeRect(14, 151, 159, 25), @"仅允许查看屏幕", [prefs() boolForKey:@"viewOnly"]);
    _visible = check(_identity, NSMakeRect(14, 183, 159, 25), @"局域网可见", [prefs() boolForKey:@"lan"]);
    _visible.toolTip = @"等待连接时在本地网段发布系统类型、临时编号和连接模式。指定对方地址时不发布。";
    _visible.target = owner;
    _visible.action = @selector(lanChanged:);
    _viewOnly.target = owner;
    _viewOnly.action = @selector(viewOnlyChanged:);
    _host = button(_identity, NSMakeRect(0, 0, 165, 38), @"开始共享", owner, @selector(share:), 0x18181b,
                   0xffffff);
    _devicePage = [[Panel alloc] initWithFrame:self.bounds];
    [self addSubview:_devicePage];
    _heading = label(_devicePage, NSZeroRect, @"设备主页", 26, 0x18181b, NSFontWeightMedium);
    _mode = label(_devicePage, NSZeroRect, @"", 12, 0x52525b);
    _restoreAuto =
        button(_devicePage, NSZeroRect, @"恢复自动选路", owner, @selector(restoreAuto:), 0xeff6ff, 0x1d4ed8);
    _restoreAuto.toolTip = @"优先使用延迟最低的 UDP，必要时使用 TCP 或已有组网中继。";
    _line = box(_devicePage, NSZeroRect, 0xe4e4e7);
    _peer = (NSComboBox*)field(_devicePage, NSMakeRect(0, 0, 251, 38), @"输入 IP 或选择设备", YES);
    _peer.toolTip = @"填写局域网、Tailscale、NetBird 或其他 VPN 地址，也可指定端口";
    _connectedPeer = label(_devicePage, NSZeroRect, @"", 14, 0x18181b, NSFontWeightMedium);
    _connectedPeer.alignment = NSTextAlignmentRight;
    _connectedPeer.selectable = YES;
    [_peer addItemsWithObjectValues:[prefs() arrayForKey:@"recent"]];
    _connect = button(_devicePage, NSMakeRect(0, 0, 88, 38), @"直连", owner, @selector(connect:), 0x18181b,
                      0xffffff);
    _form = card(_devicePage, NSZeroRect);
    _method = popup(_form, NSZeroRect, @[ @"临时配对码", @"固定密码", @"信任设备" ]);
    _method.target = owner;
    _method.action = @selector(changeMethod:);
    _method.controlSize = NSControlSizeLarge;
    _method.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
    _method.accessibilityLabel = @"验证方式";
    _validation = [NSSegmentedControl segmentedControlWithLabels:@[ @"临时配对码", @"固定密码", @"信任设备" ]
                                                    trackingMode:NSSegmentSwitchTrackingSelectOne
                                                          target:self
                                                          action:@selector(selectMethod:)];
    _validation.segmentStyle = NSSegmentStyleRounded;
    _validation.controlSize = NSControlSizeLarge;
    _validation.selectedSegment = LD_PIN;
    _validation.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
    _validation.accessibilityLabel = @"验证方式";
    [_form addSubview:_validation];
    _methodNote = label(_form, NSZeroRect, @"", 12, 0x92400e, NSFontWeightMedium);
    _code = field(_form, NSMakeRect(0, 0, 208, 34), @"8 位数字", NO, YES);
    _code.target = owner;
    _code.action = @selector(connect:);
    _request = check(_form, NSZeroRect, @"请求对方信任本机", NO);
    _request.toolTip = @"个人电脑模式会在验证成功后保存信任，其他模式需要对方确认。";
    _outbound = label(_form, NSZeroRect, @"", 13, 0x1d4ed8, NSFontWeightMedium);
    _showViewer = button(_form, NSZeroRect, @"查看画面", owner, @selector(showViewer:), 0xeff6ff, 0x1d4ed8);
    _showViewer.symbol = @"display";
    _find = button(_form, NSZeroRect, @"查找设备", owner, @selector(nearby:), 0xf4f4f5, 0x18181b);
    _find.symbol = @"list.bullet";
    _find.toolTip = @"在下方列表查找局域网与 VPN 设备";
    _strip = box(_devicePage, NSZeroRect, 0xefeff1, 10);
    _tabs = [NSMutableArray array];
    for (auto title : luma::ui::filters) {
        auto b = button(_strip, NSZeroRect, str(title), self, @selector(filter:), 0xefeff1, 0x52525b);
        b.tag = _tabs.count;
        if (luma::ui::Filter(b.tag) == luma::ui::Filter::Online)
            b.toolTip = @"只显示已回应的 Luma Direct 共享服务。";
        b.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
        [_tabs addObject:b];
    }
    _search = [NSSearchField new];
    _search.placeholderString = @"搜索设备或 IP";
    _search.sendsSearchStringImmediately = YES;
    _search.delegate = self;
    [_devicePage addSubview:_search];
    _tiles = [NSMutableArray array];
    for (unsigned i = 0; i < luma::ui::maxTiles; i++) {
        [_tiles addObject:[[LDDeviceTile alloc] initWithParent:_devicePage index:i owner:owner]];
    }
    _empty = card(_devicePage, NSZeroRect);
    _emptyMark = mark(_empty, NSZeroRect, @"network", 30, 0x52525b);
    _emptyTitle = label(_empty, NSZeroRect, @"", 17, 0x18181b, NSFontWeightSemibold);
    _emptyDetail = label(_empty, NSZeroRect, @"", 13, 0x52525b);
    _feedback = label(_devicePage, NSZeroRect, @"", 12, 0x1d4ed8, NSFontWeightMedium);
    _emptyTitle.alignment = _emptyDetail.alignment = NSTextAlignmentCenter;
    _discover = button(_empty, NSMakeRect(0, 0, 176, 35), @"查找局域网与 VPN", owner, @selector(browse:),
                       0x18181b, 0xffffff);
    _browse = button(_devicePage, NSZeroRect, @"局域网与 VPN", owner, @selector(browse:), 0xffffff, 0x18181b);
    _browse.stroke = 0xe4e4e7;
    _browse.symbol = @"network";
    _automatic = check(_devicePage, NSZeroRect, @"自动查找", [prefs() boolForKey:@"autoDiscover"]);
    _automatic.target = owner;
    _automatic.action = @selector(autoDiscover:);
    _automatic.toolTip = @"每次打开设备主页时自动列出局域网与 VPN 设备。关闭后仍可手动查找。";
    _prev = button(_devicePage, NSZeroRect, @"", self, @selector(page:), 0xffffff, 0x18181b);
    _prev.symbol = @"chevron.left";
    _prev.stroke = 0xe4e4e7;
    _prev.tag = -1;
    _prev.accessibilityLabel = @"上一页";
    _next = button(_devicePage, NSZeroRect, @"", self, @selector(page:), 0xffffff, 0x18181b);
    _next.symbol = @"chevron.right";
    _next.stroke = 0xe4e4e7;
    _next.tag = 1;
    _next.accessibilityLabel = @"下一页";
    _pages = label(_devicePage, NSZeroRect, @"", 12, 0x52525b);
    _pages.alignment = NSTextAlignmentCenter;
    _shield = mark(self, NSZeroRect, @"lock.shield", 13, 0x52525b);
    _status = label(self, NSZeroRect, @"选择附近设备，或在右上方输入对方 IP 地址。", 12, 0x52525b);
    _status.selectable = YES;
    [self syncConnecting:NO hosting:NO live:NO discovering:NO];
    return self;
}

- (void)syncConnecting:(BOOL)connecting hosting:(BOOL)hosting live:(BOOL)live discovering:(BOOL)discovering {
    _connecting = connecting;
    if (connecting || !live)
        _previewDevice = nil;
    _connectedPeer.hidden = !connecting;
    _peer.superview.hidden = connecting;
    _connectedPeer.stringValue = connecting ? [@"目标 · " stringByAppendingString:_peer.stringValue] : @"";
    _connectedPeer.toolTip = connecting ? [@"登录地址 · " stringByAppendingString:_peer.stringValue] : nil;
    _showViewer.hidden = _outbound.hidden = !connecting;
    _feedback.hidden = !live;
    if (!live) {
        _feedback.stringValue = @"";
        _feedback.toolTip = nil;
    }
    _discovering = discovering;
    _browse.title = discovering ? @"停止查找" : @"局域网与 VPN";
    _browse.bg = discovering ? 0xeff6ff : 0xffffff;
    _browse.fg = discovering ? 0x1d4ed8 : 0x18181b;
    _temporary.stringValue = live ? @"本次共享权限" : @"本机临时配对码";
    _pinCopy.hidden = live;
    _hideHome.hidden = !live;
    _hostLight.layer.backgroundColor = hex(live ? 0x15803d : hosting ? 0x2563eb : 0xa1a1aa).CGColor;
    _ownerName.stringValue = hosting ? (live ? @"共享中" : @"等待中") : @"共享本机";
    self.needsLayout = YES;
}
- (void)setIncoming:(const std::string&)incoming outgoing:(const std::string&)outgoing {
    _directory.setConnections(incoming, outgoing);
}
- (void)reload:(const std::vector<luma::LanItem>&)rows
        recent:(const std::vector<std::string>&)history
         trust:(const std::vector<std::string>&)peers {
    _directory.refresh(rows, history, peers);
    self.needsLayout = YES;
}
// A directory refresh can move a different peer into a slot before AppKit
// repaints. Bind a click to the card actually shown, even in Online results.
- (luma::ui::Device)displayedDevice:(NSInteger)slot {
    if (slot < 0 || size_t(slot) >= _displayed.size() || _tiles[slot].hidden)
        return {};
    return _displayed[slot];
}
- (luma::ui::Device)resolveChoice:(const luma::ui::Device&)choice {
    const auto& before = choice.source;
    const auto* current = _directory.find(before.ip);
    // Transport, platform, published flags and status text can change with
    // each response. A new name, source or grant needs a deliberate click.
    if (!current || current->trusted != choice.trusted || current->source.provider != before.provider ||
        current->source.label != before.label || current->source.overlay != before.overlay)
        return {};
    return *current;
}
- (void)selectMethod:(NSSegmentedControl*)sender {
    if (_method.enabled && sender.selectedSegment >= 0) {
        [_method selectItemAtIndex:sender.selectedSegment];
        [_method sendAction:_method.action to:_method.target];
    }
}
- (Action*)addressButton {
    return _copyIP;
}
- (Action*)refreshButton {
    return _refresh;
}
- (Action*)discoverButton {
    return _discover;
}
- (void)showSessionPane:(Panel*)pane selection:(Action*)selection {
    if (_sessionPane == pane)
        return;
    [self.window makeFirstResponder:nil];
    [_sessionPane removeFromSuperview];
    _sessionPane = pane;
    _devicePage.hidden = pane != nil;
    if (pane)
        [self addSubview:pane];
    for (Action* item in @[ _homeButton, _files, _web, _access, _settings ]) {
        BOOL selected = item == (selection ?: _homeButton);
        item.bg = selected ? 0xffffff : 0xf4f4f5;
        item.stroke = selected ? 0xe4e4e7 : 0;
        item.font = [NSFont systemFontOfSize:14 weight:selected ? NSFontWeightSemibold : NSFontWeightMedium];
        if (item != _access)
            item.fg = selected ? 0x18181b : 0x52525b;
    }
    self.needsLayout = YES;
}
- (void)resetSearch:(id)sender {
    [self showSessionPane:nil selection:nil];
    _search.stringValue = @"";
    _previewDevice = nil;
    _directory.filter(luma::ui::Filter::All, {});
    self.needsLayout = YES;
    if (_peer.enabled)
        [self.window makeFirstResponder:_peer];
}
- (void)controlTextDidChange:(NSNotification*)note {
    _directory.filter(_directory.selected(), trim(_search.stringValue).UTF8String);
    self.needsLayout = YES;
}
- (void)filter:(Action*)sender {
    _directory.filter(luma::ui::Filter(sender.tag), trim(_search.stringValue).UTF8String);
    self.needsLayout = YES;
}
- (void)page:(Action*)sender {
    _directory.advance(int(sender.tag));
    self.needsLayout = YES;
}
// Only navigation within this view is available to a controller. Keep
// call targets explicit so a newly added button is never implicitly trusted.
- (BOOL)navigateFromController:(NSControl*)control {
    if (control == _homeButton) {
        [self resetSearch:nil];
    } else if (control == _prev || control == _next) {
        [self page:(Action*)control];
    } else if ([control isKindOfClass:Action.class] && [_tabs containsObject:(Action*)control]) {
        [self filter:(Action*)control];
    } else {
        return NO;
    }
    return YES;
}
- (void)scrollFromController:(CGFloat)delta {
    if (delta != 0)
        [self page:delta < 0 ? _next : _prev];
}
// A key received from a remote device may only edit a search field
// explicitly focused through that same session. No global key equivalents.
- (void)searchFromController:(NSEvent*)event {
    auto editor = _search.currentEditor;
    if (!editor || self.window.firstResponder != editor ||
        (event.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagControl)))
        return;
    switch (event.keyCode) {
    case kVK_Escape:
        _search.stringValue = @"";
        [self.window makeFirstResponder:nil];
        break;
    case kVK_Return:
    case kVK_ANSI_KeypadEnter:
        [self.window makeFirstResponder:nil];
        break;
    case kVK_Delete:
        [editor deleteBackward:nil];
        break;
    case kVK_ForwardDelete:
        [editor deleteForward:nil];
        break;
    case kVK_LeftArrow:
        [editor moveLeft:nil];
        return;
    case kVK_RightArrow:
        [editor moveRight:nil];
        return;
    default: {
        auto text = event.characters;
        if (!text.length || text.length + editor.string.length - editor.selectedRange.length > 128 ||
            [text rangeOfCharacterFromSet:NSCharacterSet.controlCharacterSet].location != NSNotFound ||
            [text rangeOfCharacterFromSet:NSCharacterSet.illegalCharacterSet].location != NSNotFound ||
            (event.modifierFlags & NSEventModifierFlagFunction))
            return;
        [editor insertText:text];
        break;
    }
    }
    [self controlTextDidChange:[NSNotification notificationWithName:NSControlTextDidChangeNotification
                                                             object:_search]];
}
- (void)layout {
    [super layout];
    luma::ui::Layout d(int(NSWidth(self.bounds)), int(NSHeight(self.bounds)));
    int w = d.navWidth, h = d.height, x = d.x;
    _sidebar.frame = NSMakeRect(0, 0, w, h);
    // The device controls use dashboard coordinates. Hide the whole group
    // when a session page is open so clicks and focus cannot fall through.
    _devicePage.frame = NSMakeRect(w, 0, d.width - w, h);
    [_devicePage setBoundsOrigin:NSMakePoint(w, 0)];
    _sessionPane.frame = NSMakeRect(x, 0, d.mainWidth, h - 35);
    _divider.frame = NSMakeRect(w - 1, 0, 1, h);
    _updateButton.frame = NSMakeRect(w - 71, 21, 59, 24);
    int top = 67;
    int pitch = std::min(41, (d.localTop() - top - 4) / 5);
    for (NSView* b in @[ _homeButton, _files, _web, _access, _settings ]) {
        b.frame = NSMakeRect(15, top, w - 31, pitch - 4);
        top += pitch;
    }
    _identity.frame = NSMakeRect(15, d.localTop(), w - 31, 291);
    _refresh.frame = NSMakeRect(w - 108, 10, 29, 29);
    _addresses.frame = NSMakeRect(10, 48, w - 51, 30);
    _copyIP.frame = NSMakeRect(w - 77, 10, 29, 29);
    _pin.frame = NSMakeRect(14, 113, _hideHome.hidden ? 130 : 84, 32);
    _hideHome.frame = NSMakeRect(w - 128, 111, 82, 31);
    _pinCopy.frame = NSMakeRect(w - 84, 111, 44, 29);
    _host.frame = NSMakeRect(14, 236, w - 59, 39);
    int dy = d.header() - 108;
    _heading.frame = NSMakeRect(x, 22 + dy / 2, 154, 38);
    _restoreAuto.frame = NSMakeRect(x + 135, 25 + dy / 2, 118, 29);
    int peerWidth = std::clamp(d.mainWidth - 358, 198, 285);
    _peer.superview.frame = NSMakeRect(d.right - peerWidth - 100, 30 + dy / 2, peerWidth, 38);
    _connectedPeer.frame = NSMakeRect(d.right - peerWidth - 110, 40 + dy / 2, peerWidth, 24);
    _connect.frame = NSMakeRect(d.right - 90, 30 + dy / 2, 90, 38);
    _mode.frame = NSMakeRect(x, 71 + dy / 2, d.mainWidth, 21);
    _mode.toolTip = _mode.stringValue;
    _line.hidden = YES;
    _form.frame = NSMakeRect(x, d.header(), d.mainWidth, 61);
    // Keep the native pop-up at compact widths. Both controls use the same
    // selection and action so keyboard, menu and pointer paths stay aligned.
    bool compact = d.mainWidth < 730;
    bool trusted = _method.indexOfSelectedItem == LD_TRUSTED;
    _method.hidden = _connecting || !compact;
    _validation.hidden = _connecting || compact;
    _method.frame = NSMakeRect(12, 14, 134, 34);
    _validation.frame = NSMakeRect(12, 13, 267, 36);
    _code.superview.hidden = _connecting || trusted;
    _request.hidden = _connecting || !_request.enabled;
    _methodNote.hidden = _connecting || _request.enabled;
    int start = compact ? 155 : 291;
    int credentialW = std::clamp(d.mainWidth - start - 307, 132, 355);
    _code.superview.frame = NSMakeRect(start, 14, credentialW, 34);
    auto requestX = start + credentialW + 11;
    _request.frame = NSMakeRect(requestX, 18, 159, 25);
    auto noteX = trusted ? start : requestX;
    _methodNote.frame = NSMakeRect(noteX, 21, d.mainWidth - noteX - 130, 22);
    _outbound.frame = NSMakeRect(18, 20, d.mainWidth - 272, 24);
    _showViewer.frame = NSMakeRect(d.mainWidth - 244, 15, 109, 31);
    _find.frame = NSMakeRect(d.mainWidth - 125, 15, 109, 31);
    int offset = 4;
    for (Action* tab in _tabs) {
        const auto filter = luma::ui::Filter(tab.tag);
        if (filter == luma::ui::Filter::All)
            tab.title = [NSString stringWithFormat:@"全部设备 (%u)", _directory.total()];
        else if (filter == luma::ui::Filter::Online)
            tab.title = [NSString stringWithFormat:@"在线 (%u)", _directory.online()];
        const auto selected = _directory.selected() == filter;
        tab.bg = selected ? 0xffffff : 0xefeff1;
        tab.fg = selected ? 0x18181b : 0x52525b;
        const int tw = filter == luma::ui::Filter::All ? 100 : filter == luma::ui::Filter::Online ? 81 : 62;
        tab.frame = NSMakeRect(offset, 4, tw, 31);
        offset += tw;
    }
    const int stripWidth = offset + 4;
    _strip.frame = NSMakeRect(x, d.grid - 53, stripWidth, 39);
    const int searchWidth = std::min(d.mainWidth - stripWidth - 16, 224);
    _search.frame = NSMakeRect(d.right - searchWidth, d.grid - 46, searchWidth, 28);
    auto chosen = _previewDevice.length ? _previewDevice : trim(_peer.stringValue);
    const auto address = luma::endpointKey(chosen.UTF8String ?: "");
    _directory.capacity(d.capacity(), address);
    for (unsigned index = 0; index < luma::ui::maxTiles; ++index) {
        auto tile = _tiles[index];
        auto item = _directory.at(index);
        tile.hidden = !item;
        tile.use.enabled = !_connecting && (!item || !item->connected());
        if (tile.hidden)
            continue;
        auto pos = d.tile(index);
        tile.frame = NSMakeRect(pos.x, pos.y, pos.w, pos.h);
        _displayed[index] = *item;
        const BOOL selected = item->source.ip == address;
        [tile present:*item selected:selected connected:selected && _connecting && _showViewer.enabled];
    }
    _empty.hidden = _directory.count() > 0;
    if (!_empty.hidden) {
        int area = std::min(305, h - d.grid - 86);
        _empty.frame = NSMakeRect(x, d.grid, d.mainWidth, area);
        int mid = d.mainWidth / 2;
        bool filtered = _directory.selected() != luma::ui::Filter::All || _directory.searching();
        _discover.hidden = _discovering;
        int center = area / 2 + (_discover.hidden ? 22 : 0);
        _emptyMark.frame = NSMakeRect(mid - 22, center - 76, 44, 40);
        _emptyMark.image = [NSImage imageWithSystemSymbolName:filtered ? @"magnifyingglass" : @"network"
                                     accessibilityDescription:nil];
        _emptyTitle.frame = NSMakeRect(12, center - 22, d.mainWidth - 24, 26);
        _emptyDetail.frame = NSMakeRect(12, center + 11, d.mainWidth - 24, 22);
        _discover.frame = NSMakeRect(mid - 92, center + 53, 184, 36);
        if (_directory.selected() == luma::ui::Filter::Online && !_directory.searching()) {
            _emptyTitle.stringValue = @"暂未收到共享服务响应";
            _emptyDetail.stringValue = _discovering ? @"请确认对方已开启共享，或从「全部设备」选择地址直连。"
                                                    : @"点击查找设备，或从「全部设备」选择地址直连。";
        } else if (filtered) {
            _emptyTitle.stringValue = @"没有符合条件的设备";
            _emptyDetail.stringValue = @"清空搜索内容或选择「全部设备」查看其他设备。";
        } else {
            _emptyTitle.stringValue = _discovering ? @"正在查找附近设备" : @"连接另一台电脑";
            _emptyDetail.stringValue =
                _discovering ? @"让对方开启共享和局域网可见，或检查本机 VPN 的连接状态。"
                             : @"同一局域网、NetBird 或 Tailscale 可直接查找，也可填写对方 IP。";
        }
    }
    _browse.frame = NSMakeRect(x, h - 69, 142, 31);
    _automatic.frame = NSMakeRect(x + 155, h - 65, 94, 24);
    _prev.frame = NSMakeRect(d.right - 138, h - 68, 30, 29);
    _next.frame = NSMakeRect(d.right - 30, h - 68, 30, 29);
    _pages.frame = NSMakeRect(d.right - 107, h - 62, 75, 21);
    _prev.hidden = _next.hidden = _pages.hidden = _directory.pages() <= 1;
    // Keep host telemetry visible while the user filters or pages through devices.
    _feedback.frame = NSMakeRect(x + 254, h - 63, d.mainWidth - 254 - (_pages.hidden ? 0 : 154), 22);
    _prev.enabled = _directory.page() > 0;
    _next.enabled = _directory.page() + 1 < _directory.pages();
    _pages.stringValue = [NSString stringWithFormat:@"%u / %u", _directory.page() + 1, _directory.pages()];
    _shield.frame = NSMakeRect(x, h - 28, 16, 18);
    _status.frame = NSMakeRect(x + 22, h - 29, d.mainWidth - 22, 22);
}
@end
