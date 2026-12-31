#pragma once
// A modeless panel keeps the remote desktop, Finder and the local user in
// control. Show metadata for the active offer only. Never preview clipboard
// contents or persist a clipboard history here.
@interface LDTransfers : Panel
@property (nonatomic, strong) Action *accept, *cancel, *configure;
- (instancetype)initWithOwner:(id)owner;
- (void)refresh:(const luma::ui::FilePanel&)data live:(BOOL)live clip:(NSString*)clip;
@end
@implementation LDTransfers {
    NSTextField *_badge, *_local, *_remote, *_localNote, *_remoteNote, *_state, *_summary, *_hint, *_sync;
    NSProgressIndicator* _progress;
    Action* _reveal;
}
- (instancetype)initWithOwner:(id)owner {
    if (!(self = [super initWithFrame:NSMakeRect(0, 0, 714, 427)]))
        return nil;
    self.fill = hex(0xfafafa);
    label(self, NSMakeRect(24, 21, 377, 37), @"文件传输与剪贴板", 23, 0x18181b, NSFontWeightMedium);
    _badge = label(self, NSMakeRect(420, 29, 270, 22), @"", 13, 0x1d4ed8, NSFontWeightMedium);
    _badge.alignment = NSTextAlignmentRight;
    label(self, NSMakeRect(25, 60, 656, 23),
          @"在任一端复制或剪切，直接到另一端粘贴。传输中可按 Shift + F5 取消。", 13, 0x52525b);
    auto left = card(self, NSMakeRect(24, 98, 325, 113));
    auto right = card(self, NSMakeRect(365, 98, 325, 113));
    for (NSView* side in @[ left, right ]) {
        bool local = side == left;
        mark(side, NSMakeRect(16, 14, 21, 22), local ? @"laptopcomputer" : @"desktopcomputer", 16);
        label(side, NSMakeRect(43, 15, 207, 23), local ? @"本机" : @"远端", 14, 0x18181b,
              NSFontWeightSemibold);
        box(side, NSMakeRect(18, 44, 289, 1), 0xe4e4e7);
    }
    _local = label(left, NSMakeRect(16, 55, 293, 22), @"", 14);
    _remote = label(right, NSMakeRect(16, 55, 293, 22), @"", 14);
    _localNote = label(left, NSMakeRect(16, 81, 293, 22), @"", 12, 0x52525b);
    _remoteNote = label(right, NSMakeRect(16, 81, 293, 22), @"", 12, 0x52525b);
    auto transfer = card(self, NSMakeRect(24, 227, 399, 173));
    _state = label(transfer, NSMakeRect(17, 16, 362, 25), @"", 15, 0x18181b, NSFontWeightSemibold);
    _summary = label(transfer, NSMakeRect(17, 50, 362, 22), @"", 13, 0x52525b);
    _progress = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(18, 78, 361, 16)];
    _progress.indeterminate = NO;
    _progress.style = NSProgressIndicatorStyleBar;
    _progress.maxValue = 100.;
    [transfer addSubview:_progress];
    _cancel = button(transfer, NSMakeRect(169, 118, 94, 34), @"取消传输", owner, @selector(cancelFile:),
                     0xf4f4f5, 0x18181b);
    _accept = button(transfer, NSMakeRect(272, 118, 108, 34), @"接收并复制", owner, @selector(acceptFile:),
                     0x18181b, 0xffffff);
    _reveal = button(transfer, NSMakeRect(244, 118, 136, 34), @"在访达中查看", self, @selector(revealInbox:),
                     0x18181b, 0xffffff);
    _reveal.hidden = YES;
    auto copy = card(self, NSMakeRect(439, 227, 251, 173), 0xf4f4f5);
    label(copy, NSMakeRect(17, 16, 216, 24), @"共享剪贴板", 15, 0x18181b, NSFontWeightSemibold);
    _sync = label(copy, NSMakeRect(17, 46, 217, 40), @"", 13, 0x1d4ed8);
    _sync.maximumNumberOfLines = 2;
    _sync.lineBreakMode = NSLineBreakByWordWrapping;
    _sync.cell.wraps = YES;
    _hint = label(copy, NSMakeRect(17, 79, 216, 66), @"", 12, 0x52525b);
    _hint.maximumNumberOfLines = 3;
    _hint.lineBreakMode = NSLineBreakByWordWrapping;
    _hint.cell.wraps = YES;
    _configure = button(copy, NSMakeRect(17, 121, 112, 32), @"性能与键鼠", owner, @selector(fileSettings:),
                        0xffffff, 0x18181b);
    _configure.stroke = 0xe4e4e7;
    return self;
}
- (void)revealInbox:(id)sender {
    if (sender != _reveal || _reveal.hidden)
        return;
    // Use only the local application folder, never a name from a peer.
    NSURL* support = [NSFileManager.defaultManager URLsForDirectory:NSApplicationSupportDirectory
                                                          inDomains:NSUserDomainMask]
                         .firstObject;
    NSURL* folder = [support URLByAppendingPathComponent:@"Luma Direct" isDirectory:YES];
    NSDictionary* info =
        [folder resourceValuesForKeys:@[ NSURLIsDirectoryKey, NSURLIsSymbolicLinkKey, NSURLIsPackageKey ]
                                error:nil];
    if (!folder.isFileURL || ![info[NSURLIsDirectoryKey] boolValue] ||
        ![info[NSURLIsSymbolicLinkKey] isEqual:@NO] || ![info[NSURLIsPackageKey] isEqual:@NO] ||
        ![NSWorkspace.sharedWorkspace openURL:folder])
        NSBeep();
}
- (void)refresh:(const luma::ui::FilePanel&)data live:(BOOL)live clip:(NSString*)clip {
    _badge.stringValue = live ? @"已连接" : @"尚未建立连接";
    _badge.textColor = hex(live ? 0x15803d : 0x52525b);
    auto item = str(data.title());
    bool incoming = data.incoming();
    _local.stringValue = !item.length                            ? @"在访达中复制文件"
                         : !incoming                             ? item
                         : data.info.state == LD_FILES_RECEIVED  ? @"可在访达中直接粘贴"
                         : data.info.state == LD_FILES_SAVED     ? @"文件已保存，剪贴板未更新"
                         : data.info.state == LD_FILES_AVAILABLE ? @"等待接收"
                                                                 : @"正在接收远端文件";
    _local.toolTip = _local.stringValue;
    _remote.stringValue = !item.length                            ? @"等待远端复制文件"
                          : incoming                              ? item
                          : data.info.state == LD_FILES_SENT      ? @"远端可直接粘贴"
                          : data.info.state == LD_FILES_CUT_READY ? @"等待在远端粘贴移动"
                          : data.info.state == LD_FILES_SENDING   ? @"正在发送至远端"
                                                                  : @"远端设备";
    _remote.toolTip = _remote.stringValue;
    _localNote.stringValue = !incoming || !item.length              ? @"支持多个文件及文件夹"
                             : data.info.state == LD_FILES_SAVED    ? @"可在访达中找回本次接收的文件"
                             : data.info.state == LD_FILES_RECEIVED ? @"在目标文件夹按 ⌘V 粘贴"
                                                                    : @"接收完成后即可直接粘贴";
    _remoteNote.stringValue = incoming && item.length ? @"文件来自远端" : @"双方启用后自动同步";
    _state.stringValue = live ? str(data.status()) : @"文件传输";
    _summary.stringValue = live ? str(data.details()) : @"请在两端的「性能与键鼠」中开启文件传输。";
    _progress.doubleValue = data.progress();
    _cancel.enabled = data.canCancel();
    _accept.enabled = data.canAct();
    _accept.hidden = !data.canAct();
    _cancel.hidden = !data.canCancel();
    _reveal.hidden = !live || !data.available() || data.info.state != LD_FILES_SAVED;
    [_cancel setFrameOrigin:NSMakePoint(data.canAct() ? 169 : 286, 118)];
    _accept.title = str(data.action());
    _sync.stringValue = clip;
    _sync.toolTip = clip;
    _hint.frame = NSMakeRect(17, live ? 93 : 76, 217, live ? 65 : 41);
    _configure.hidden = live;
    if (!live)
        _hint.stringValue = @"仅同步连接后新复制的内容。";
    else if (!data.available())
        _hint.stringValue = @"两端均开启后重新连接。仅查看模式不传输剪贴板和文件。";
    else if (data.info.state == LD_FILES_SAVED)
        _hint.stringValue = @"本次收件已保留。点「在访达中查看」打开收件目录，手动将文件移到目标位置。";
    else
        _hint.stringValue =
            @"可直接在另一端粘贴。剪切移动成功后，原件备份至「下载 / Luma Direct / 剪切备份」。";
}
@end
static NSSwitch* toggleChoice(NSView* parent, CGFloat y, NSString* text, NSString* hint, NSString* key) {
    label(parent, NSMakeRect(15, y, 255, 21), text, 13, 0x18181b, NSFontWeightMedium);
    if (hint.length)
        label(parent, NSMakeRect(15, y + 19, 259, 19), hint, 11.5, 0x52525b);
    NSSwitch* sw = [[NSSwitch alloc]
        initWithFrame:NSMakeRect(NSWidth(parent.bounds) - 59, y + (hint.length ? 6 : -1), 43, 25)];
    sw.state = [prefs() boolForKey:key] ? NSControlStateValueOn : NSControlStateValueOff;
    sw.accessibilityLabel = text;
    [parent addSubview:sw];
    return sw;
}
