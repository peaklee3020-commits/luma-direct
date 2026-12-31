#pragma once

// Only explicit actions copy a browser URL or PIN. Mark the item
// private so the session clipboard and compatible history tools skip it.
#if defined(LUMA_UI_TEST) || defined(LUMA_VAULT_TEST)
static bool simulateWebPasteboardBusy = false;
#endif
static bool putPrivateText(const std::string& value) {
#if defined(LUMA_UI_TEST) || defined(LUMA_VAULT_TEST)
    return !value.empty() && !simulateWebPasteboardBusy;
#else
    @autoreleasepool {
        NSPasteboardItem* item = [NSPasteboardItem new];
        if (![item setData:[NSData data] forType:@"org.nspasteboard.ConcealedType"] ||
            ![item setData:[NSData data] forType:@"org.nspasteboard.TransientType"] ||
            ![item setString:str(value) forType:NSPasteboardTypeString])
            return false;
        // Prepare the complete private item before taking clipboard ownership.
        auto payload = @[ item ];
        auto board = NSPasteboard.generalPasteboard;
        if (!board)
            return false;
        [board prepareForNewContentsWithOptions:NSPasteboardContentsCurrentHostOnly];
        return [board writeObjects:payload];
    }
#endif
}

@interface LDWebPanel : Panel
@property (nonatomic, strong) NSTextField* nameField;
@property (nonatomic, strong) NSPopUpButton *links, *sites;
@property (nonatomic, strong) Action *create, *linkCopy, *linkOnly, *toggle, *rotate, *removeLink, *renew;
@property (nonatomic, readonly) BOOL startRequested;
@property (nonatomic, copy) BOOL (^accessChanged)(void);
@property (nonatomic, strong) NSButton* allowControl;
- (instancetype)initWithVault:(luma::Vault&)vault restricted:(BOOL)viewOnly;
- (void)configureForSharing:(BOOL)sharing;
@end

@implementation LDWebPanel {
    std::unique_ptr<luma::ui::WebForm> _state;
    NSTextField *_count, *_detail, *_addressHint, *_fingerprint, *_feedback, *_warning;
    BOOL _alreadySharing;
}
- (instancetype)initWithVault:(luma::Vault&)vault restricted:(BOOL)viewOnly {
    if (!(self = [super initWithFrame:NSMakeRect(0, 0, 716, 398)]))
        return nil;
    _state = std::make_unique<luma::ui::WebForm>(vault, viewOnly);
    self.fill = hex(0xfafafa);
    auto entries = card(self, NSMakeRect(0, 0, 352, 372));
    auto address = card(self, NSMakeRect(364, 0, 352, 196));
    auto tls = card(self, NSMakeRect(364, 208, 352, 164));
    auto heading = ^(Panel* p, NSString* text, NSString* symbol) {
      mark(p, NSMakeRect(16, 12, 20, 24), symbol, 14);
      return label(p, NSMakeRect(43, 14, 292, 23), text, 15, 0x18181b, NSFontWeightSemibold);
    };
    auto hint = ^(Panel* p, CGFloat y, NSString* text) {
      return label(p, NSMakeRect(16, y, 322, 19), text, 11.5, 0x52525b);
    };
    _count = heading(entries, @"访问链接", @"link");
    _nameField = field(entries, NSMakeRect(16, 48, 225, 35), @"链接名称，如「家庭平板」");
    _nameField.accessibilityLabel = @"新链接名称";
    _create =
        button(entries, NSMakeRect(249, 48, 87, 35), @"新建链接", self, @selector(add:), 0x18181b, 0xffffff);
    _allowControl = check(entries, NSMakeRect(16, 94, 318, 22), @"允许键盘与鼠标控制", NO);
    hint(entries, 121, @"默认仅查看。本机共享时选「仅查看」会限制所有链接。");
    box(entries, NSMakeRect(16, 153, 320, 1), 0xe4e4e7);
    label(entries, NSMakeRect(16, 169, 302, 22), @"管理已有链接", 13, 0x18181b, NSFontWeightMedium);
    _links = popup(entries, NSMakeRect(13, 200, 326, 27), @[]);
    _links.accessibilityLabel = @"管理已有链接";
    _links.target = self;
    _links.action = @selector(selectLink:);
    _detail = hint(entries, 230, @"");
    _toggle = button(entries, NSMakeRect(16, 263, 92, 32), @"停用", self, @selector(editLink:));
    _rotate = button(entries, NSMakeRect(116, 263, 120, 32), @"重新生成", self, @selector(editLink:));
    _rotate.tag = luma::ui::WebForm::Rotate;
    _removeLink = button(entries, NSMakeRect(244, 263, 92, 32), @"删除", self, @selector(editLink:), 0xfef2f2,
                         0xb91c1c);
    _removeLink.tag = luma::ui::WebForm::Remove;
    _warning = hint(entries, 314, @"链接长期有效，持有者可直接访问，请勿公开。");
    _warning.textColor = hex(0x92400e);
    hint(entries, 336, @"同一时间仅允许一个控制端接入。");
    heading(address, @"访问地址", @"network");
    _sites = popup(address, NSMakeRect(13, 49, 238, 27), @[]);
    _sites.accessibilityLabel = @"HTTPS 访问地址";
    _sites.target = self;
    _sites.action = @selector(selectAddress:);
    button(address, NSMakeRect(258, 46, 78, 29), @"刷新", self, @selector(refresh:));
    _addressHint = hint(address, 85, @"");
    _linkCopy = button(address, NSMakeRect(16, 113, 211, 35), @"复制并开始共享", self, @selector(exportLink:),
                       0x18181b, 0xffffff);
    _linkOnly = button(address, NSMakeRect(235, 113, 101, 35), @"仅复制", self, @selector(exportLink:));
    hint(address, 160, @"请保留 HTTPS 端口 49329，使用代理时将此 IP 设为直连。");
    heading(tls, @"HTTPS 证书", @"lock.shield");
    hint(tls, 42, @"SHA-256 指纹");
    _fingerprint = label(tls, NSMakeRect(16, 65, 321, 42), @"", 11.2, 0x27272a);
    _fingerprint.font = [NSFont monospacedSystemFontOfSize:10.25 weight:NSFontWeightRegular];
    _fingerprint.lineBreakMode = NSLineBreakByClipping;
    _fingerprint.maximumNumberOfLines = 2;
    _fingerprint.selectable = YES;
    _renew = button(tls, NSMakeRect(16, 116, 110, 31), @"重新签发", self, @selector(editLink:));
    _renew.tag = luma::ui::WebForm::Renew;
    label(tls, NSMakeRect(136, 123, 204, 19), @"换 IP 后重新复制，原授权保留。", 11.5, 0x52525b);
    _feedback = label(self, NSMakeRect(2, 380, 711, 18),
                      @"当前未共享。「仅复制」不会启动共享。更改即时保存。", 12, 0x52525b);
    [self populate];
    return self;
}
- (void)configureForSharing:(BOOL)sharing {
    _alreadySharing = sharing;
    _linkOnly.hidden = _alreadySharing;
    _linkCopy.frame = NSMakeRect(16, 113, _linkOnly.hidden ? 320 : 211, 35);
    _linkCopy.title = _linkOnly.hidden ? @"复制 HTTPS 链接" : @"复制并开始共享";
    if (_alreadySharing)
        _feedback.stringValue = @"本机共享保持运行。链接变更即时保存，复制链接不会更新临时码。";
}
- (BOOL)publishChanges {
    [self populate];
    if (!_accessChanged || _accessChanged())
        return YES;
    [self feedback:@"链接已保存，正在重新载入访问设置。请等主页显示共享已就绪。" error:YES];
    return NO;
}
- (void)feedback:(NSString*)value error:(BOOL)error {
    _feedback.stringValue = value;
    _feedback.textColor = hex(error ? 0xb91c1c : 0x15803d);
    _feedback.accessibilityLabel = value;
}
- (void)sync {
    auto& s = *_state;
    _count.stringValue = str(s.count());
    _create.enabled = _allowControl.enabled = _nameField.enabled = !s.full();
    _links.enabled = _toggle.enabled = _rotate.enabled = _removeLink.enabled = s.available();
    _links.toolTip = s.available() ? str(s.rows[s.selection].name) : nil;
    _linkCopy.enabled = _linkOnly.enabled = s.canCopy();
    _renew.enabled = !s.fingerprint.empty();
    _sites.enabled = !s.addresses.empty();
    _detail.stringValue = str(s.details());
    _detail.textColor = hex(s.enabled() ? 0x15803d : 0x52525b);
    _addressHint.stringValue = str(s.shareHint());
    _toggle.title = s.enabled() ? @"停用" : @"启用";
    _toggle.tag = s.enabled() ? luma::ui::WebForm::Disable : luma::ui::WebForm::Enable;
    auto& fp = s.fingerprint;
    _fingerprint.stringValue =
        fp.size() == 95 ? str(fp.substr(0, 47) + "\n" + fp.substr(48)) : @"新建链接时会生成证书";
    _fingerprint.toolTip = str(fp);
}
- (void)populate {
    auto& s = *_state;
    [_links removeAllItems];
    if (s.rows.empty())
        [_links addItemWithTitle:str(s.title(0))];
    for (unsigned i = 0; i < s.rows.size(); i++)
        [_links addItemWithTitle:str(s.title(i))];
    [_links selectItemAtIndex:s.selection];
    [_sites removeAllItems];
    if (s.addresses.empty())
        [_sites addItemWithTitle:@"等待网络"];
    for (auto& ip : s.addresses)
        [_sites addItemWithTitle:str(ip)];
    [_sites selectItemAtIndex:s.site];
    [self sync];
}
- (void)selectLink:(id)sender {
    _state->selection = unsigned(_links.indexOfSelectedItem);
    [self sync];
    [self feedback:_detail.stringValue error:NO];
}
- (void)selectAddress:(id)sender {
    _state->site = unsigned(_sites.indexOfSelectedItem);
    [self sync];
    [self feedback:@"已选择访问地址。请重新复制链接。" error:NO];
}
- (void)refresh:(id)sender {
    _state->refreshAddresses();
    [self populate];
    [self feedback:_state->addresses.empty() ? @"等待共享网卡上线。" : @"地址已刷新，请核对后复制链接。"
             error:_state->addresses.empty()];
}
- (void)add:(id)sender {
    auto name = trim(_nameField.stringValue);
    if (!name.length || [name lengthOfBytesUsingEncoding:NSUTF8StringEncoding] > 103) {
        [self feedback:@"请输入简短的链接名称，最多 103 个英文字符或 34 个常用汉字。" error:YES];
        [self.window makeFirstResponder:_nameField];
        return;
    }
    if (!_state->add(name.UTF8String, _allowControl.state != 0)) {
        [self feedback:@"新建失败。请检查链接名称、链接数量和钥匙串状态。" error:YES];
        return;
    }
    _nameField.stringValue = @"";
    _allowControl.state = NSControlStateValueOff;
    if (![self publishChanges])
        return;
    [self feedback:@"链接已创建，尚未复制。请核对权限和访问地址。" error:NO];
}
- (void)apply:(luma::ui::WebForm::Action)action {
    if (!_state->edit(action)) {
        [self feedback:@"未能保存。请检查钥匙串状态后重试，原设置仍然有效。" error:YES];
        return;
    }
    if (![self publishChanges])
        return;
    [self feedback:str(luma::ui::WebForm::success(action)) error:NO];
}
- (void)editLink:(NSButton*)sender {
    using Form = luma::ui::WebForm;
    auto action = Form::Action(sender.tag);
    if (!_state->available())
        return;
    auto warning = Form::confirm(action);
    if (!warning[0]) {
        [self apply:action];
        return;
    }
    if (!self.window || self.window.attachedSheet)
        return;
    auto a = [NSAlert new];
    a.messageText = action == Form::Renew
                        ? @"重新签发 HTTPS 证书？"
                        : [NSString stringWithFormat:@"%@链接「%@」？", sender.title,
                                                     str(_state->rows[_state->selection].name)];
    a.informativeText = str(warning);
    a.alertStyle = NSAlertStyleWarning;
    [a addButtonWithTitle:@"取消"];
    auto apply = [a addButtonWithTitle:sender.title];
    apply.keyEquivalent = @"";
    apply.hasDestructiveAction = YES;
    [a beginSheetModalForWindow:self.window
              completionHandler:^(NSModalResponse response) {
                if (response == NSAlertSecondButtonReturn)
                    [self apply:action];
              }];
}
- (void)exportLink:(id)sender {
    if (sender != _linkCopy && sender != _linkOnly)
        return;
    if (_state->copy(putPrivateText)) {
        if (sender == _linkCopy && !_alreadySharing && self.window.sheetParent) {
            _startRequested = YES;
            [self.window.sheetParent endSheet:self.window returnCode:NSAlertFirstButtonReturn];
            return;
        }
        [self feedback:_alreadySharing
                           ? @"已复制 HTTPS 链接。共享继续运行，同一时间只接受一个控制端。"
                           : @"已复制 HTTPS 链接，未启动共享。需要连接时请在主页点击「开始共享」。"
                 error:NO];
        return;
    }
    _state->refreshAddresses();
    [self populate];
    [self feedback:@"复制失败，请核对网卡、链接状态和剪贴板后重试。" error:YES];
}
@end
