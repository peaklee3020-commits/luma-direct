// Synthetic isolated pasteboards, private temporary directories and loopback
// connections. Never read or write the signed-in user's real clipboard.
#ifdef _WIN32
#include "windows-board.hpp"
#include <shlobj.h>
#else
#include "../native/mac/clipboard.hpp"
#endif
#include <thread>
#include "clipboard-shortcut.hpp"
#include "file-batch.hpp"
#include <cstdio>
#include <fstream>
#include <filesystem>
namespace fs = std::filesystem;
using namespace luma;
using namespace std::chrono_literals;
#ifdef _WIN32
constexpr unsigned platform = LD_WINDOWS;
#else
constexpr unsigned platform = LD_MAC;
#endif
static void pump() {
#ifdef _WIN32
    Sleep(5);
#else
    @autoreleasepool {
        [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.005]];
    }
#endif
}
#ifndef _WIN32
static std::string filename(const fs::path& p) {
    auto u = p.u8string();
    return std::string((const char*)u.data(), u.size());
}
#endif
static unsigned expect(const Connection& c, unsigned wanted) {
    auto end = Clock::now() + 12s;
    while (Clock::now() < end) {
        LDEvent e{};
        if (ld_poll(c->s, &e)) {
            if (e.kind == wanted)
                return e.config.platform;
            if (e.kind == LD_END) {
                fprintf(stderr, "%s\n", e.text);
                abort();
            }
        }
        pump();
    }
    fprintf(stderr, "Missing session event %u\n", wanted);
    abort();
}
static std::string literal = "文件 🌱 Rich text";
static std::string rich = "<p><b>文件 🌱</b> <i>Rich text</i><img "
                          "src=\"https://example.invalid/private\"><script>bad()</script></p>";
struct Board {
    Connection link;
    fs::path root;
#ifdef _WIN32
    std::thread worker;
#else
    NSPasteboard* board;
    std::shared_ptr<MacClipboard> clip;
#endif
    explicit Board(Connection c) : link(std::move(c)) {
        root = fs::temp_directory_path() /
               ("luma-private-" + std::to_string(ld_pin()) + "-" + std::to_string(ld_pin()));
        assert(fs::create_directory(root));
        assert(fs::create_directory(root / "downloads"));
#ifdef _WIN32
        assert(local_board::fileRoots(link->s, (root / "inbox").wstring(), (root / "downloads").wstring()));
        worker = std::thread(clipboardWorker, link, nullptr, local_board::change.load());
#else
        board = [NSPasteboard
            pasteboardWithName:[@"direct.luma.files.test." stringByAppendingString:NSUUID.UUID.UUIDString]];
        [board clearContents];
        clip = std::make_shared<MacClipboard>(link, board, false);
        auto target = filename(root / "inbox");
        auto downloads = filename(root / "downloads");
        assert(ld_file_roots(link->s, (const uint8_t*)target.data(), target.size(),
                             (const uint8_t*)downloads.data(), downloads.size()));
        ld_file_cache_observe(link->s, board.changeCount);
#endif
    }
    ~Board() {
        link->cancel();
#ifdef _WIN32
        worker.join();
        local_board::empty();
#else
        clip.reset();
        [board releaseGlobally];
#endif
        fs::remove_all(root);
    }
    void tick() {
#ifndef _WIN32
        clip->tick();
#endif
        pump();
    }
    template <class Predicate> void until(Predicate p, const char* what) {
        auto end = Clock::now() + (filebatch::large ? 100s : 12s);
        while (Clock::now() < end) {
            tick();
            if (p())
                return;
        }
        auto s = ld_file_info(link->s);
        fprintf(stderr, "Timeout %s, state %u, %llu / %llu bytes\n", what, s.state,
                (unsigned long long)s.done_bytes, (unsigned long long)s.total_bytes);
        abort();
    }
    void sendRich() {
#ifdef _WIN32
        std::lock_guard lock(local_board::guard);
        auto previous = local_board::change.load();
        auto text = wide(literal);
        assert(writeData(CF_UNICODETEXT, text.c_str(), (text.size() + 1) * 2, true));
        std::string doc = "Version:0.9\r\nStartHTML:-1\r\nEndHTML:-1\r\n<html><body><!--StartFragment-->" +
                          rich + "<!--EndFragment--></body></html>";
        assert(writeData(local_board::format(L"HTML Format"), doc.c_str(), doc.size() + 1));
        if (link->pasteKey) {
            // A notification can precede the first non-empty delayed render.
            // There is no newer sequence until the worker requests the data.
            local_board::change = previous;
            local_board::renderOnRead = CF_UNICODETEXT;
            local_board::busy = 2;
            link->clipboardRefresh = true;
        }
#else
        auto item = [NSPasteboardItem new];
        assert(
            [item setString:[NSString stringWithUTF8String:literal.c_str()] forType:NSPasteboardTypeString]);
        assert([item setString:[NSString stringWithUTF8String:rich.c_str()] forType:NSPasteboardTypeHTML]);
        [board clearContents];
        assert([board writeObjects:@[ item ]]);
        tick();
#endif
    }
    void readRich() {
        std::string html;
        until(
            [&] {
#ifdef _WIN32
                std::lock_guard lock(local_board::guard);
                if (!local_board::has(local_board::format(L"direct.luma.desktop.clipboard.v2")))
                    return false;
                auto data = getData(local_board::format(L"HTML Format"), LD_MAX_COPY);
                assert(!data.empty());
                auto p = getData(CF_UNICODETEXT, LD_MAX_TEXT);
                auto wanted = wide(literal);
                assert(p.size() >= (wanted.size() + 1) * 2 &&
                       !memcmp(p.data(), wanted.c_str(), (wanted.size() + 1) * 2));
                auto doc = std::string((const char*)data.data(), data.size());
                auto offset = [&](std::string key) {
                    return std::stoul(doc.substr(doc.find(key) + key.size(), 10));
                };
                auto a = offset("StartFragment:"), b = offset("EndFragment:");
                assert(a < b && b <= doc.size());
                html = doc.substr(a, b - a);
#else
                if (![board.types containsObject:@"direct.luma.desktop.clipboard.v2"])
                    return false;
                assert([[board stringForType:NSPasteboardTypeString]
                    isEqualToString:[NSString stringWithUTF8String:literal.c_str()]]);
                auto data = [board stringForType:NSPasteboardTypeHTML];
                assert(data.length);
                html = data.UTF8String;
#endif
                return true;
            },
            "rich text");
        assert(html.find("<b>文件 🌱</b>") != std::string::npos &&
               html.find("<i>Rich text</i>") != std::string::npos);
        assert(html.find("example.invalid") == std::string::npos && html.find("bad()") == std::string::npos);
    }
    void shellOnly() {
#ifdef _WIN32
        auto dir = root / u8"报告";
        filebatch::write(dir);
        const auto file = dir.wstring();
        const ClipboardFormats formats;
        Bytes id{1, 0, 0, 0, 12, 0, 0, 0, 14, 0, 0, 0, 0, 0, 3, 0, 17, 0, 0};
        {
            std::lock_guard lock(local_board::guard);
            const DWORD before = local_board::change;
            assert(writeData(formats.name, file.c_str(), 2 * (file.size() + 1), true));
            // If the shell promises multiple items, neither its text label
            // nor the first name is a complete selection.
            id[0] = 2;
            assert(writeData(formats.items, id.data(), id.size()));
            assert(writeData(CF_UNICODETEXT, L"label", 12));
            LocalSelection partial, disabled, old;
            partial.read(formats, true, 0, before);
            assert(partial.data.empty() && partial.hint);
            id[0] = 1;
            assert(writeData(formats.items, id.data(), id.size()));
            disabled.read(formats, false, 0, before);
            assert(disabled.data.empty() && disabled.hint);
            old.read(formats, true, 0, local_board::change);
            assert(old.data.empty());
            DWORD flag = 0;
            assert(writeData(formats.cloud, &flag, sizeof flag));
            LocalSelection restricted;
            restricted.read(formats, true, 0, before);
            assert(restricted.data.empty() && restricted.hint);
            assert(writeData(formats.name, file.c_str(), 2 * (file.size() + 1), true));
            assert(writeData(formats.items, id.data(), id.size()));
            local_board::change = before;
            local_board::renderOnRead = formats.name;
            link->clipboardRefresh = true;
        }
        until([&] { return ld_file_info(link->s).state == LD_FILES_SENT; }, "Explorer file-only receipt");
        assert(!link->clipboardHint.load() && fs::exists(dir));
        assert(!strcmp(copyStatus(link, false), "文件已同步"));
        pasteImmediately(link);
        std::this_thread::sleep_for(200ms);
#else
        until([&] { return ld_file_info(link->s).state == LD_FILES_RECEIVED; }, "Explorer fallback");
        auto urls = [board readObjectsForClasses:@[ [NSURL class] ]
                                         options:@{
                                             NSPasteboardURLReadingFileURLsOnlyKey : @YES
                                         }];
        assert(urls.count == 1);
        NSURL* delivered = urls.firstObject;
        auto dir = fs::path(delivered.path.UTF8String);
        auto rel = dir.lexically_relative(root / "inbox");
        assert(!rel.empty() && *rel.begin() != "..");
        filebatch::verify(dir);
        for (auto expected : {LDInput{LD_KEY, 227, 1}, LDInput{LD_KEY, 25, 1}, LDInput{LD_KEY, 25, 0},
                              LDInput{LD_KEY, 227, 0}}) {
            Media m;
            assert(ld_receive(link->s, &m, 2200) == 1 && m.input.kind == expected.kind &&
                   m.input.x == expected.x && m.input.y == expected.y);
        }
        Media duplicate;
        assert(ld_receive(link->s, &duplicate, 35) == 0);
#endif
        puts("PASS delayed Explorer FileNameW and single IDList, pasted full directory once");
    }
    void sendFiles(bool cut = false, bool host = false, bool late = false) {
        auto dir = root / u8"报告";
        filebatch::write(dir);
        fs::create_directory(root / "one");
        fs::create_directory(root / "two");
        std::ofstream(root / "one" / "name.txt", std::ios::binary) << "first";
        std::ofstream(root / "two" / "name.txt", std::ios::binary) << "second";
        std::vector<fs::path> selected{dir, root / "one" / "name.txt", root / "two" / "name.txt"};
        auto started = Clock::now();
#ifdef _WIN32
        DROPFILES header{};
        header.pFiles = sizeof(header);
        header.fWide = TRUE;
        std::wstring paths;
        for (auto& p : selected) {
            if (link->pasteKey && !cut)
                paths += L"\\\\?\\";
            paths += p.wstring();
            paths += wchar_t(0);
        }
        Bytes data(sizeof(header) + 2 * (paths.size() + 1));
        memcpy(data.data(), &header, sizeof(header));
        memcpy(data.data() + sizeof(header), paths.c_str(), data.size() - sizeof(header));
        const auto stamp = local_board::change.load();
        const auto epoch = ld_copy_epoch(link->s);
        assert(!offerFiles(link->s, data, false, stamp - 1, epoch));
        assert(!offerFiles(link->s, data, false, stamp, epoch - 1));
        {
            std::lock_guard lock(local_board::guard);
            assert(writeData(CF_HDROP, data.data(), data.size(), true));
            if (cut)
                assert(filemove::setDropEffect(true));
            (void)host;
            assert(!late);
            if (link->pasteKey && !cut && !filebatch::large)
                local_board::delayedDrops = 3;
            if (link->pasteKey)
                pasteImmediately(link);
        }
#else
        auto list = [NSMutableArray new];
        for (auto& p : selected)
            [list addObject:[NSURL fileURLWithPath:[NSString stringWithUTF8String:filename(p).c_str()]]];
        if (cut && host)
            assert(link->finderCommand && link->finderCommand(27));
        [board clearContents];
        assert([board writeObjects:list]);
        tick();
        if (cut && !host) {
            if (late) {
                // Finder first copies normally. The Mac user later chooses
                // Move Here while Windows already has that copy.
                until([&] { return ld_file_info(link->s).state == LD_FILES_SENT; }, "initial copy");
                started = Clock::now();
                link->input(LD_KEY, 227, 1);
                link->input(LD_KEY, 226, 1);
            }
            assert(clip->prepareMove());
            if (late) {
                link->input(LD_KEY, 25, 1);
                link->input(LD_KEY, 25, 0);
                link->input(LD_KEY, 226, 0);
                link->input(LD_KEY, 227, 0);
                if (filebatch::large) {
                    until([&] { return ld_file_info(link->s).done_bytes > 0; }, "move started");
                    auto before = ld_file_info(link->s);
                    assert(before.state == LD_FILES_SENDING && clip->prepareMove());
                    assert(ld_file_info(link->s).done_bytes >= before.done_bytes);
                }
            }
        }
#endif
        // Only the OS copy above initiates delivery. No panel action or F5.
        until([&] { return ld_file_info(link->s).state == (cut ? LD_FILES_CUT_READY : LD_FILES_SENT); },
              "file delivery acknowledgment");
        auto elapsed = Clock::now() - started;
        if (filebatch::large) {
            printf("Delivered %u entries in %lld ms\n", 5 + filebatch::extras,
                   (long long)std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
        }
#ifdef _WIN32
        if (!filebatch::large && link->pasteKey && !cut) {
            assert(!local_board::delayedDrops && local_board::dropReads >= 4);
            puts("PASS Explorer files delivered despite three unavailable same-version reads");
        }
        if (filebatch::large && link->pasteKey && !cut) {
            assert(elapsed > 8s);
            std::this_thread::sleep_for(950ms);
            pasteImmediately(link);
        }
#else
        if (late) {
            // Re-enter the viewer's exact prepare hook. In a long transfer the
            // original paste has expired, so the user presses Move Here again.
            if (filebatch::large) {
                assert(elapsed > 8s);
                link->input(LD_KEY, 227, 1);
                link->input(LD_KEY, 226, 1);
            }
            assert(clip->prepareMove());
            assert(ld_file_info(link->s).state == LD_FILES_CUT_READY);
            if (filebatch::large) {
                link->input(LD_KEY, 25, 1);
                link->input(LD_KEY, 25, 0);
                link->input(LD_KEY, 226, 0);
                link->input(LD_KEY, 227, 0);
            }
            puts("PASS Move Here retry preserves the ready transfer");
        }
#endif
        for (auto& p : selected)
            assert(fs::exists(p));
        if (cut) {
            until([&] { return ld_file_info(link->s).state == LD_FILES_MOVED; }, "native paste completion");
            for (auto& p : selected)
                assert(!fs::exists(p));
            auto archive = root / "downloads" / "Luma Direct" / u8"剪切备份";
            auto saved = fs::directory_iterator(archive)->path();
            filebatch::verify(saved / u8"报告");
            assert(fs::file_size(saved / "name.txt") == 5 && fs::file_size(saved / "name (2).txt") == 6);
        }
        auto f = ld_file_info(link->s);
        assert(f.entries == 5 + filebatch::extras && f.total_bytes == filebatch::total &&
               f.done_bytes == f.total_bytes);
    }
    void readFiles(bool cut = false, bool late = false, [[maybe_unused]] bool windowsViewer = false) {
        until(
            [&] {
                if (ld_file_info(link->s).state != LD_FILES_RECEIVED)
                    return false;
#ifdef _WIN32
                std::lock_guard lock(local_board::guard);
                return !late || filemove::cutSelection();
#else
                assert(!late);
                return true;
#endif
            },
            "file receipt");
#ifndef _WIN32
        // Start the quiet interval at delivery. Verifying both destinations
        // first can take longer than the Windows viewer's 950 ms retry delay.
        if (windowsViewer)
            expectAfterWrite(link, true, filebatch::large);
#endif
        std::vector<fs::path> paths;
#ifdef _WIN32
        std::unique_lock lock(local_board::guard);
        assert(local_board::has(local_board::format(L"direct.luma.desktop.clipboard.v2")));
        assert(filemove::cutSelection() == cut);
        auto h = (HDROP)local_board::get(CF_HDROP);
        assert(h && DragQueryFileW(h, 0xffffffff, nullptr, 0) == 3);
        for (unsigned i = 0; i < 3; i++) {
            wchar_t name[8192]{};
            assert(DragQueryFileW(h, i, name, 8192) > 0);
            paths.emplace_back(name);
        }
#else
        assert([board.types containsObject:@"direct.luma.desktop.clipboard.v2"]);
        auto urls = [board readObjectsForClasses:@[ [NSURL class] ]
                                         options:@{
                                             NSPasteboardURLReadingFileURLsOnlyKey : @YES
                                         }];
        assert(urls.count == 3);
        for (NSURL* url in urls)
            paths.emplace_back(url.path.UTF8String);
#endif
        for (auto& p : paths) {
            auto rel = p.lexically_relative(root / "inbox");
            assert(!rel.empty() && *rel.begin() != "..");
        }
        using filebatch::read;
        filebatch::verify(paths[0]);
        assert(read(paths[1]) == "first" && read(paths[2]) == "second");
#ifdef _WIN32
        lock.unlock();
        if (late) {
            unsigned held = 0, pressed = 0, released = 0;
            for (unsigned i = 0; i < 24; ++i) {
                Media m;
                if (ld_receive(link->s, &m, released ? 60 : 2250) != 1)
                    break;
                assert(m.input.kind == LD_KEY);
                auto key = m.input.x;
                if (key >= 224 && key < 232) {
                    unsigned bit = 1u << (key - 224);
                    held = m.input.y ? held | bit : held & ~bit;
                } else {
                    assert(key == 25 && (held == 1 || held == 16));
                    if (m.input.y)
                        ++pressed;
                    else
                        ++released;
                }
            }
            assert(!held && pressed == 1 && released == 1);
            puts("PASS late Finder Move Here after normal copy yields one Ctrl+V on Windows");
        }
#else
        assert(link->finderCommand && link->finderCommand(25) == cut);
#endif
        if (cut) {
            // Wine resolves open-by-ID only beneath its volume hint. The
            // actual clipboard selection must still leave the staging tree.
            auto chosen = root / "inbox" / u8"粘贴位置";
            assert(fs::create_directory(chosen));
            for (unsigned i = 0; i < 35; i++)
                tick();
            for (auto& p : paths) {
                fs::rename(p, chosen / p.filename());
                tick();
            }
            filebatch::verify(chosen / u8"报告");
            assert(read(chosen / "name.txt") == "first");
            assert(read(chosen / "name (2).txt") == "second");
        } else {
            const auto downloads = root / "downloads";
            const auto inbox = downloads / "Luma Direct";
            assert(!fs::exists(inbox));
            for (auto& chosen : {downloads, inbox}) {
                if (chosen == inbox)
                    assert(fs::create_directory(chosen));
                for (auto& path : paths)
                    fs::copy(path, chosen / path.filename(), fs::copy_options::recursive);
                assert(std::distance(fs::directory_iterator(chosen), fs::directory_iterator()) == 3);
                filebatch::verify(chosen / u8"报告");
                assert(read(chosen / "name.txt") == "first");
                assert(read(chosen / "name (2).txt") == "second");
            }
            puts("PASS two native paste targets, no extra inbox or duplicate roots");
        }
    }
    void verifyCacheLifetime(bool host) {
        auto wait = [&](std::chrono::seconds duration) {
            auto end = Clock::now() + duration;
            while (Clock::now() < end)
                tick();
        };
        auto batches = [&] {
            unsigned count = 0;
            for (auto& item : fs::directory_iterator(root / "inbox" / "Luma Direct")) {
                if (item.path().filename().string().starts_with("Luma-")) {
                    assert(fs::is_directory(item.path() / "Files"));
                    assert(fs::is_regular_file(item.path() / ".luma-clipboard-v1"));
                    ++count;
                }
            }
            return count;
        };
        auto targets = [&] {
            auto downloads = root / "downloads";
            for (auto& dir : {downloads, downloads / "Luma Direct"}) {
                filebatch::verify(dir / u8"报告");
                assert(filebatch::read(dir / "name.txt") == "first");
                assert(filebatch::read(dir / "name (2).txt") == "second");
                assert(std::distance(fs::directory_iterator(dir), fs::directory_iterator()) ==
                       (dir == downloads ? 4 : 3));
            }
        };
        // The host already replaced its clipboard by sending the return
        // batch. The viewer still needs its copy for another paste.
        assert(batches() == 1);
        wait(35s);
        assert(batches() == ((!host || filebatch::large) ? 1u : 0u));
        targets();
        if (!host)
            sendRich();
        wait(36s);
        if (filebatch::large) {
            assert(batches() == 1);
            wait(279s);
        }
        assert(batches() == 0);
        targets();
        puts("PASS native cache lifetime, expired batches removed and both paste targets intact");
    }
};
int test(int argc, char** argv) {
    assert(argc == 5 || argc == 6);
    bool host = !strcmp(argv[1], "host");
    unsigned port = atoi(argv[2]);
    unsigned flags = LD_CLIP | LD_FILES | LD_MAP;
    if (!strcmp(argv[3], "tcp"))
        flags |= LD_TCP_ONLY;
    auto peer = "127.0.0.1:" + std::to_string(host ? port + 1 : port);
    // Pace the large selection below 28 Mbps so its paste definitely expires.
    auto cfg = config(platform, 0, filebatch::large ? 28 : 0, LD_AVC, flags);
    auto c = std::make_shared<Link>(ld_start(host, peer.c_str(), host ? port : port + 1, argv[4], cfg));
    assert(c->s);
    if (host) {
        expect(c, LD_READY);
        expect(c, LD_APPROVE);
        ld_approve(c->s);
    }
    const auto remote = expect(c, LD_LIVE);
#ifdef _WIN32
    if (!host && remote == LD_MAC)
        trackTestCopies(c);
#endif
    assert(ld_file_enabled(c->s));
    Board board(c);
#ifndef _WIN32
    board.clip->connectFinder([] { return 42; });
#endif
    if (argc == 6 && !strcmp(argv[5], "shell")) {
        assert((host ? platform == LD_MAC : platform == LD_WINDOWS));
        if (!host)
            std::this_thread::sleep_for(220ms);
        board.shellOnly();
        return 0;
    }
    if (argc == 6) {
        bool late = !strcmp(argv[5], "move-late");
        bool sender = host == (!strcmp(argv[5], "cut-host"));
        if (sender) {
            std::this_thread::sleep_for(230ms);
            board.sendFiles(true, host, late);
            board.sendRich();
            board.until([&] { return ld_copy_status(c->s) == LD_COPY_WRITTEN; }, "cut complete handshake");
            std::this_thread::sleep_for(80ms);
        } else {
            board.readFiles(true, late);
            board.until(
                [&] {
#ifdef _WIN32
                    std::lock_guard lock(local_board::guard);
                    return local_board::has(CF_UNICODETEXT);
#else
                    return [board.board.types containsObject:NSPasteboardTypeString];
#endif
                },
                "remote files archived after confirmed paste");
            board.readRich();
            std::this_thread::sleep_for(170ms);
        }
        puts("PASS native clipboard cut: same-volume move of all roots, recoverable originals");
        return 0;
    }
    if (host) {
        board.readRich();
        board.sendRich();
        board.readFiles(false, false, remote == LD_WINDOWS);
        board.sendFiles();
        std::this_thread::sleep_for(100ms);
    } else {
        std::this_thread::sleep_for(220ms);
        board.sendRich();
        board.readRich();
        board.sendFiles();
        board.readFiles();
        std::this_thread::sleep_for(160ms);
    }
    if (filebatch::checkLifetime)
        board.verifyCacheLifetime(host);
    puts("PASS isolated clipboard: styled HTML + Unicode, multi-file, folder, empty directory, duplicate "
         "names and both directions");
    return 0;
}
int main(int argc, char** argv) {
    setbuf(stdout, nullptr);
#ifdef _WIN32
    return test(argc, argv);
#else
    @autoreleasepool {
        return test(argc, argv);
    }
#endif
}
