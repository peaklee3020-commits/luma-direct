// Run the real native Windows-to-Mac keyboard and clipboard path over local
// QUIC and TLS. All CG events and pasteboard operations stay in process.
#define LUMA_DESKTOP_WIRE
#include "desktop-fixture.hpp"
#include "../native/mac/clipboard-move.hpp"
#include <fstream>

// Replace only the directory lookup in MacClipboard. Never consult the
// logged-in user's Downloads, Application Support or pasteboard.
@interface TestFolders : NSObject
@property (copy) NSURL *inbox, *downloads;
+ (instancetype)defaultManager;
- (NSArray<NSURL*>*)URLsForDirectory:(NSSearchPathDirectory)directory inDomains:(NSSearchPathDomainMask)mask;
@end
@implementation TestFolders
+ (instancetype)defaultManager {
    static TestFolders* instance = [TestFolders new];
    return instance;
}
- (NSArray<NSURL*>*)URLsForDirectory:(NSSearchPathDirectory)directory inDomains:(NSSearchPathDomainMask)mask {
    assert(mask == NSUserDomainMask);
    assert(directory == NSApplicationSupportDirectory || directory == NSDownloadsDirectory);
    NSURL* url = directory == NSApplicationSupportDirectory ? self.inbox : self.downloads;
    return url ? @[ url ] : @[];
}
@end

@interface TestPasteItem : NSObject
@property (strong) NSMutableDictionary<NSString*, NSData*>* contents;
@end
static dispatch_block_t beforeWrite;
@implementation TestPasteItem
- (instancetype)init {
    if ((self = [super init]))
        _contents = [NSMutableDictionary dictionary];
    return self;
}
- (BOOL)setString:(NSString*)s forType:(NSString*)type {
    _contents[type] = [s dataUsingEncoding:NSUTF8StringEncoding];
    if (beforeWrite && [type hasPrefix:@"direct.luma.desktop.clipboard."]) {
        dispatch_block_t task = beforeWrite;
        beforeWrite = nil;
        task();
    }
    return YES;
}
- (BOOL)setData:(NSData*)data forType:(NSString*)type {
    _contents[type] = data;
    return YES;
}
@end
@interface TestPasteboard : NSObject
@property NSInteger accessBehavior;
@property NSInteger changeCount;
@property (copy) NSArray<TestPasteItem*>* items;
@end
@implementation TestPasteboard
- (NSArray*)types {
    return self.items.firstObject.contents.allKeys;
}
- (NSData*)dataForType:(NSString*)type {
    return self.items.firstObject.contents[type];
}
- (NSString*)stringForType:(NSString*)type {
    return [[NSString alloc] initWithData:[self dataForType:type] encoding:NSUTF8StringEncoding];
}
- (NSInteger)clearContents {
    self.items = nil;
    return ++_changeCount;
}
- (BOOL)writeObjects:(NSArray*)items {
    self.items = items;
    ++_changeCount;
    return YES;
}
- (void)copyText:(NSString*)text {
    auto item = [TestPasteItem new];
    [item setString:text forType:@"text"];
    self.items = @[ item ];
    ++_changeCount;
}
- (NSArray*)readObjectsForClasses:(NSArray*)classes options:(NSDictionary*)options {
    assert(classes.count == 1 && classes.firstObject == [NSURL class] && [options[@"files"] boolValue]);
    auto urls = [NSMutableArray new];
    for (TestPasteItem* item in self.items) {
        NSString* spec = [[NSString alloc] initWithData:item.contents[@"path"] encoding:NSUTF8StringEncoding];
        NSURL* url = [NSURL URLWithString:spec];
        assert(url.isFileURL);
        [urls addObject:url];
    }
    return urls;
}
- (NSString*)availableTypeFromArray:(NSArray*)types {
    for (NSString* t in types)
        if ([self dataForType:t])
            return t;
    return nil;
}
@end

static std::vector<uint64_t> observations, fileStamps;
static void observeVersion(LDSession* s, uint64_t stamp) {
    observations.push_back(stamp);
    ld_file_cache_observe(s, stamp);
}
static void fileResult(LDSession* s, uint32_t serial, uint32_t ok, uint64_t stamp) {
    assert(ok ? stamp && !observations.empty() && observations.back() == stamp : !stamp);
    fileStamps.push_back(stamp);
    ld_file_result_at(s, serial, ok, stamp);
}

#define NSPasteboard TestPasteboard
#define NSPasteboardItem TestPasteItem
#define NSPasteboardTypeString @"text"
#define NSPasteboardTypeFileURL @"path"
#define NSPasteboardTypePNG @"png"
#define NSPasteboardTypeTIFF @"tiff"
#define NSPasteboardTypeRTF @"rtf"
#define NSPasteboardTypeHTML @"html"
#define NSPasteboardURLReadingFileURLsOnlyKey @"files"
#define NSDocumentTypeDocumentAttribute @"type"
#define NSHTMLTextDocumentType @"html"
#define NSCharacterEncodingDocumentAttribute @"encoding"
#define NSFileManager TestFolders
#define ld_file_cache_observe observeVersion
#define ld_file_result_at fileResult
#include "../native/mac/clipboard.mm"
#undef ld_file_result_at
#undef ld_file_cache_observe
#undef NSFileManager
#undef ld_receive

namespace {
using namespace luma;
namespace fs = std::filesystem;

struct FileRoots {
    fs::path root, inbox, downloads;
    FileRoots() {
        auto pattern = (fs::temp_directory_path() / "luma-copy.XXXXXXXX").string();
        assert(mkdtemp(pattern.data()));
        root = fs::canonical(pattern);
        inbox = root / "Application Support";
        downloads = root / "Downloads";
        assert(fs::create_directory(inbox) && fs::create_directory(downloads));
        auto folders = TestFolders.defaultManager;
        folders.inbox = [NSURL fileURLWithPath:@(inbox.c_str()) isDirectory:YES];
        folders.downloads = [NSURL fileURLWithPath:@(downloads.c_str()) isDirectory:YES];
    }
    ~FileRoots() {
        TestFolders.defaultManager.inbox = nil;
        TestFolders.defaultManager.downloads = nil;
        fs::remove_all(root);
    }
};
static void until(const char* reason, auto ready) {
    const auto deadline = Clock::now() + 4s;
    while (!ready()) {
        if (Clock::now() > deadline) {
            fprintf(stderr, "Timeout: %s\n", reason);
            abort();
        }
        // The shipping input worker asks the main queue for the file target.
        @autoreleasepool {
            [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.002]];
        }
    }
}
static LDConfig waitEvent(LDSession* session, unsigned kind) {
    LDEvent e{};
    until("native session", [&] {
        while (ld_poll(session, &e)) {
            assert(e.kind != LD_END);
            if (e.kind == kind)
                return true;
        }
        return false;
    });
    return e.config;
}

static void sendText(LDSession* v, const char* text) {
    assert(ld_copy_send(v, LD_TEXT, (const uint8_t*)text, strlen(text)));
}
static void expectText(LDSession* v, const char* text) {
    ClipItem item;
    until("Mac-to-Windows text", [&] { return ld_copy_read(v, &item) == 1; });
    assert(item.kind == LD_TEXT && ClipText(item).plain == text);
    ld_copy_result(v, item.serial, 1);
}
static void filePastes(LDSession* from, LDSession* to, MacClipboard& clipboard, TestPasteboard* board,
                       const FileRoots& roots) {
    const auto file = roots.root / "中文 #1.txt";
    const auto dir = roots.root / "folder";
    const auto child = dir / file.filename();
    assert(fs::create_directory(dir));
    assert(std::ofstream(file) << "top");
    assert(std::ofstream(child) << "nested");
    auto copy = [&](const std::vector<fs::path>& selection) {
        const auto old = board.changeCount;
        const auto writes = fileStamps.size(), seen = observations.size();
        std::string list;
        for (const auto& path : selection)
            list += path.string() + '\0';
        assert(ld_file_copy(from, (const uint8_t*)list.data(), list.size(), 0));
        until("native file delivery", [&] {
            clipboard.tick();
            return board.changeCount != old && ld_file_info(from).state == LD_FILES_SENT &&
                   ld_file_info(to).state == LD_FILES_RECEIVED;
        });
        assert(observations.size() == seen + 1 && fileStamps.size() == writes + 1);
        assert(fileStamps.back() == uint64_t(board.changeCount));
        assert(board.items.count == selection.size());
        for (TestPasteItem* item in board.items)
            assert(item.contents[sourceMark] && item.contents[NSPasteboardTypeFileURL]);
    };
    auto paste = [&](const fs::path& target, const std::vector<fs::path>& selection) {
        const auto seen = observations.size();
        clipboard.tick();
        assert(observations.size() == seen);
        auto urls = [board readObjectsForClasses:@[ [NSURL class] ]
                                         options:@{
                                             NSPasteboardURLReadingFileURLsOnlyKey : @YES
                                         }];
        assert(urls.count == selection.size());
        assert(fs::is_empty(target));
        size_t i = 0;
        for (NSURL* url in urls) {
            fs::path source(url.path.UTF8String);
            const auto files = source.parent_path();
            assert(files.filename() == "Files");
            assert(files.parent_path().parent_path() == roots.inbox / "Luma Direct");
            assert(source.filename() == selection.at(i++).filename());
            fs::copy(source, target / source.filename(), fs::copy_options::recursive);
        }
        assert(size_t(std::distance(fs::directory_iterator(target), fs::directory_iterator())) ==
               selection.size());
        if (fs::exists(target / file.filename()))
            assert(fs::file_size(target / file.filename()) == 3);
        if (fs::exists(target / dir.filename()))
            assert(fs::file_size(target / dir.filename() / child.filename()) == 6);
    };
    // The same clipboard can be pasted repeatedly. Neither destination
    // should acquire a second, generated directory containing the file.
    copy({file});
    paste(roots.downloads, {file});
    const auto legacy = roots.downloads / "Luma Direct";
    assert(fs::create_directory(legacy));
    paste(legacy, {file});
    const auto folderOnly = roots.root / "folder-only", mixed = roots.root / "mixed";
    assert(fs::create_directory(folderOnly) && fs::create_directory(mixed));
    copy({dir});
    paste(folderOnly, {dir});
    copy({file, dir});
    paste(mixed, {file, dir});
    assert(fs::file_size(file) == 3 && fs::file_size(child) == 6);

    // A competing local copy must leave the completed download recoverable
    // without granting it a valid clipboard ownership stamp.
    const auto saved = roots.root / "unpublished.txt";
    assert(std::ofstream(saved) << "recover");
    beforeWrite = ^{
      [board copyText:@"local text wins"];
    };
    const auto writes = fileStamps.size();
    auto list = saved.string() + '\0';
    assert(ld_file_copy(from, (const uint8_t*)list.data(), list.size(), 0));
    until("superseded file delivery", [&] {
        clipboard.tick();
        return fileStamps.size() > writes;
    });
    assert(!beforeWrite && fileStamps.back() == 0);
    assert([[board stringForType:@"text"] isEqualToString:@"local text wins"]);
    until("recoverable file", [&] { return ld_file_info(to).state == LD_FILES_SAVED; });
    clipboard.tick();
    expectText(from, "local text wins");
    assert(observations.back() == uint64_t(board.changeCount));
    size_t copies = 0;
    for (auto& item : fs::recursive_directory_iterator(roots.inbox)) {
        if (item.path().filename() == saved.filename() && item.file_size() == 7)
            ++copies;
    }
    assert(copies == 1);
}
static void exercise(bool tcp) {
    SyntheticDesktop trace;
    host = &trace;
    auto flags = unsigned(LD_MAP | LD_CLIP | LD_FILES) | (tcp ? unsigned(LD_TCP_ONLY) : 0u);
    auto port = uint32_t(59819 + tcp);
    const auto pin = std::to_string(ld_pin()), peer = "127.0.0.1:" + std::to_string(port);
    auto server = std::make_shared<Link>(ld_connect_bound(
        1, "", port, pin.c_str(), config(LD_MAC, 1, 40, LD_AVC, flags), nullptr, LD_PIN, "127.0.0.1"));
    auto h = server->s;
    assert(h);
    waitEvent(h, LD_READY);
    auto viewer = std::make_shared<Link>(
        ld_start(0, peer.c_str(), 0, pin.c_str(), config(LD_WINDOWS, 1, 40, LD_AVC, flags)));
    auto v = viewer->s;
    assert(v);
    waitEvent(h, LD_APPROVE);
    ld_approve(h);
    for (auto s : {h, v}) {
        auto config = waitEvent(s, LD_LIVE);
        assert((config.flags & flags) == flags && config.platform == unsigned(s == h ? LD_WINDOWS : LD_MAC));
        assert(ld_stats(s).transport == (tcp ? 2u : 1u));
    }
    auto target = std::make_shared<InputTarget>();
    LDDisplayList list{2, 1, 0, {{1, 1920, 1080, LD_DISPLAY_MAIN}, {2, 1920, 1080, 0}}};
    auto screen = [&](unsigned id) {
        if (list.active != id) {
            assert(ld_select_display(v, id));
            until("host selection", [&] { return ld_take_display(h) == id; });
        }
        target->set(0);
        list.active = id;
        assert(ld_publish_displays(h, &list));
        uint8_t marker[] = {0, 0, 0, 1, 0x65, (uint8_t)id};
        assert(ld_video(h, marker, sizeof(marker), 1920, 1080, LD_AVC, 1));
        target->set(id == 1 ? trace.main.id : trace.side.id);
        Media frame;
        until("viewer keyframe", [&] { return ld_receive_video(v, &frame, 1, 0) == 1; });
        assert(frame.key && ld_displays(v).active == id);
    };
    screen(1);
    std::thread events(receiveInput, server, .5, target);
    FileRoots files;
    auto board = [TestPasteboard new];
    board.changeCount = 7;
    const auto seen = observations.size();
    auto clipboard = std::make_shared<MacClipboard>(server, board);
    clipboard->tick();
    assert(observations.size() == seen + 1 && observations.back() == 7);
    auto key = [&](int usage, bool down) { ld_input(v, {LD_KEY, usage, down}); };
    auto shortcut = [&](int usage, int ctrl = 224) {
        key(ctrl, 1);
        key(usage, 1);
        key(usage, 0);
        key(ctrl, 0);
    };
    auto count = [&]() {
        std::lock_guard lock(trace.lock);
        return trace.events.size();
    };
    unsigned cursor = 0;
    auto expect = [&](bool down, CGKeyCode key, CGEventFlags flags = kCGEventFlagMaskCommand) {
        until("ordered keyboard output", [&] { return count() > cursor; });
        std::lock_guard lock(trace.lock);
        auto e = trace.events[cursor++];
        if (e.key != key || e.flags != flags || e.type != (down ? kCGEventKeyDown : kCGEventKeyUp)) {
            fprintf(stderr, "bad synthetic event %u, received %u %llu expected %u %llu\n", cursor, e.key,
                    (unsigned long long)e.flags, key, (unsigned long long)flags);
            abort();
        }
        assert(e.revision == ld_display_revision(h));
    };
    auto command = [&](CGKeyCode code, CGKeyCode modifier = 55) {
        expect(true, modifier);
        expect(true, code);
        expect(false, code);
        expect(false, modifier, 0);
    };
    // No Finder file target means Command+X stays a regular text cut.
    clipboard->connectFinder([] { return 0; });
    shortcut(27);
    command(7);
    clipboard->connectFinder([] { return 42; });
    shortcut(27);
    command(8);
    // Normal local copy must retire the previous pending file-cut intent.
    shortcut(6);
    command(8);
    [board copyText:@"Mac 已复制"];
    clipboard->tick();
    expectText(v, "Mac 已复制");
    assert(observations.back() == uint64_t(board.changeCount));
    shortcut(25, 228);
    command(9, 54);

    // Paste must wait until the OS-side board has accepted the item.
    sendText(v, "Windows 中文文本");
    shortcut(25);
    expect(true, 55);
    expect(false, 55, 0);
    assert([[board stringForType:@"text"] isEqualToString:@"Mac 已复制"]);
    until("Windows-to-Mac paste", [&] {
        clipboard->tick();
        return ld_copy_status(v) == LD_COPY_WRITTEN;
    });
    assert([[board stringForType:@"text"] isEqualToString:@"Windows 中文文本"]);
    assert(observations.back() == uint64_t(board.changeCount));
    command(9);

    // A paste requested on screen 1 must not execute on screen 2, even if
    // clipboard delivery itself finishes after the selection is accepted.
    sendText(v, "clipboard survives a switch");
    shortcut(25);
    expect(true, 55);
    expect(false, 55, 0);
    screen(2);
    until("delivery after switch", [&] {
        clipboard->tick();
        return ld_copy_status(v) == LD_COPY_WRITTEN;
    });
    assert([[board stringForType:@"text"] isEqualToString:@"clipboard survives a switch"]);
    key(224, 1);
    key(6, 1);
    key(6, 0);
    key(25, 1);
    key(25, 0);
    key(224, 0);
    expect(true, 55);
    expect(true, 8);
    expect(false, 8);
    expect(true, 9);
    expect(false, 9);
    expect(false, 55, 0);
    // Model a foreground app finishing Command+C while Luma is preparing
    // the previously received Windows item, before pasteboard ownership.
    beforeWrite = ^{
      [board copyText:@"newer Mac copy"];
    };
    sendText(v, "old Windows copy");
    shortcut(25);
    expect(true, 55);
    expect(false, 55, 0);
    until("concurrent native copy", [&] {
        clipboard->tick();
        return !beforeWrite;
    });
    assert([[board stringForType:@"text"] isEqualToString:@"newer Mac copy"]);
    clipboard->tick();
    expectText(v, "newer Mac copy");
    until("superseded transfer", [&] { return ld_copy_status(v) == LD_COPY_UNCONFIRMED; });
    assert(count() == cursor);
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150400
    if (@available(macOS 15.4, *)) {
        board.accessBehavior = NSPasteboardAccessBehaviorAlwaysDeny;
        assert(clipboard->readDenied());
        [board copyText:@"excluded by access policy"];
        clipboard->tick();
        assert(ld_copy_status(h) == LD_COPY_IDLE);
        board.accessBehavior = NSPasteboardAccessBehaviorAlwaysAllow;
        assert(!clipboard->readDenied());
    }
#endif
    // A background image conversion commits its final version on the same
    // main queue as file URLs, including when the preceding board was text.
    NSData* pixel = [[NSData alloc]
        initWithBase64EncodedString:@"iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8A"
                                    @"AQUBAScY42YAAAAASUVORK5CYII="
                            options:0];
    const auto imageVersion = observations.size();
    assert(ld_copy_send(v, LD_PNG, (const uint8_t*)pixel.bytes, pixel.length));
    until("image clipboard version", [&] {
        clipboard->tick();
        return [board dataForType:NSPasteboardTypePNG].length && ld_copy_status(v) == LD_COPY_WRITTEN;
    });
    assert(observations.size() == imageVersion + 1 && observations.back() == uint64_t(board.changeCount));
    filePastes(v, h, *clipboard, board, files);
    {
        // Exercise native publication on the control side as well. Its
        // inbox must work even if no recovery directory is available.
        FileRoots viewerFiles;
        TestFolders.defaultManager.downloads = nil;
        auto remoteBoard = [TestPasteboard new];
        auto remoteClip = std::make_shared<MacClipboard>(viewer, remoteBoard);
        filePastes(h, v, *remoteClip, remoteBoard, viewerFiles);
    }
    viewer->cancel();
    server->cancel();
    events.join();
    host = nullptr;
    printf("PASS native %s Ctrl+C/V to Mac Command+C/V, clipboard, deferred paste, copy conflict, screen "
           "change, dual file roots and repeated pastes\n",
           tcp ? "TLS" : "QUIC");
}
} // namespace
int main() {
    @autoreleasepool {
        exercise(false);
        exercise(true);
    }
}
