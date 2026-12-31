// Synthetic input sources only. No TIS selection, system preferences, or CGEvents.
#include "../native/mac/input-source.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <string>

using namespace luma::ime;

// Advance a synthetic main queue explicitly. The production scheduler is
// never allowed to retain the session, repeat a toggle, or notify twice.
static void testVerification() {
    const Source first{@"abc", @"layout", nil}, second{@"cn", @"app", @"pinyin"};
    struct Link {
        bool stop = false;
    };
    struct Snapshot {
        std::vector<Source> list;
        Source current;
        unsigned* attempts;
        bool select(size_t i) {
            assert(i == 1);
            ++*attempts;
            return true;
        }
    };
    auto session = std::make_shared<Link>();
    std::atomic<uint64_t> generation{0};
    std::deque<std::function<void()>> tasks;
    auto step = [&] {
        assert(tasks.size() == 1);
        auto task = std::move(tasks.front());
        tasks.pop_front();
        task();
    };
    unsigned attempts = 0;
    bool focused = true;
    std::string status;
    Snapshot snapshot{{first, second}, first, &attempts};
    auto start = [&] {
        assert(tasks.empty());
        status.clear();
        attempts = 0;
        focused = true;
        snapshot.current = first;
        auto pending = activeRequest(session, generation);
        verify(
            Result{first, nullptr, second}, pending, [&](auto task) { tasks.push_back(task); },
            [&] { return focused; }, [&] { return snapshot; },
            [&](const char* result) {
                assert(status.empty());
                status = result;
            });
        assert(status.empty() && tasks.size() == 1);
    };
    start();
    snapshot.current = second;
    step();
    assert(status == "changed" && attempts == 0 && tasks.empty());
    for (bool succeeds : {true, false}) {
        start();
        step();
        assert(status.empty() && attempts == 1);
        if (succeeds)
            snapshot.current = second;
        step();
        assert(status == (succeeds ? "changed" : "unchanged") && attempts == 1 && tasks.empty());
    }
    start();
    focused = false;
    step();
    assert(status == "unchanged" && attempts == 0 && tasks.empty());
    start();
    ++generation; // viewer reset or superseding request
    step();
    assert(status.empty() && attempts == 0 && tasks.empty());
    start();
    step();
    session->stop = true;
    step();
    assert(status.empty() && attempts == 1 && tasks.empty());
    session->stop = false;
    start();
    session.reset();
    step();
    assert(status.empty() && attempts == 0 && tasks.empty());
    puts("PASS IME verification queue, bounded recovery, focus change, reset, stop and expired session");
}
int main() {
    @autoreleasepool {
        testVerification();
        const Source abc{@"abc", @"keyboard", nil};
        const Source chinese{@"ime-CN", @"ime", @"pinyin"};
        const Source alias{@"ime-CN.alternate", @"ime", @"pinyin"};
        const Source english{@"ime-CN", @"ime", @"roman"};
        const Source other{@"ext-CN", @"other-ime", @"pinyin"};
        assert(chinese.same(alias) && !chinese.same(english) && !chinese.same(other));
        assert(!abc.same({@"us", @"keyboard", nil}));

        // A successful API call alone is not evidence of a changed input source.
        unsigned selects = 0;
        size_t target = 0;
        auto select = [&](size_t i) {
            ++selects;
            target = i;
            return true;
        };
        std::vector<LDInput> sent;
        auto post = [&](LDInput event) { sent.push_back(event); };
        auto changed = change({abc, chinese}, abc, {}, select, post);
        assert(selects == 1 && target == 1 && sent.empty());
        assert(!strcmp(changed.status(abc), "unchanged"));
        assert(!strcmp(changed.status(chinese), "changed"));
        assert(!strcmp(changed.status({}), "unavailable"));
        assert(selects == 1 && sent.empty());

        // A mode alias must not be mistaken for another source. Distinct
        // input methods that support the same language must remain distinct.
        changed = change({abc, chinese, alias, other}, alias, {}, select, post);
        assert(selects == 2 && target == 3 && sent.empty());
        assert(!strcmp(changed.status(chinese), "unchanged"));
        changed = change({abc, chinese, english}, chinese, {}, select, post);
        assert(selects == 3 && target == 2 && sent.empty());

        const auto controlSpace = @{
            (__bridge NSString*)kHISymbolicHotKeyEnabled : @YES,
            (__bridge NSString*)kHISymbolicHotKeyCode : @(kVK_Space),
            (__bridge NSString*)kHISymbolicHotKeyModifiers : @(controlKey)
        };
        const auto next = @{
            (__bridge NSString*)kHISymbolicHotKeyEnabled : @YES,
            (__bridge NSString*)kHISymbolicHotKeyCode : @(kVK_Space),
            (__bridge NSString*)kHISymbolicHotKeyModifiers : @(controlKey | optionKey)
        };
        auto shortcuts = bindings(@[ controlSpace, next ], @{});
        assert(shortcuts.previous && shortcuts.next);
        changed = change({abc, chinese}, chinese, shortcuts, select, post);
        assert(selects == 3 && sent.size() == 4);
        assert(sent[0].x == 224 && sent[0].y && sent[1].x == 44 && sent[1].y);
        assert(sent[2].x == 44 && !sent[2].y && sent[3].x == 224 && !sent[3].y);
        assert(!strcmp(changed.status(abc), "changed"));
        assert(!strcmp(changed.status(alias), "unchanged"));
        assert(selects == 3 && sent.size() == 4);
        sent.clear();
        changed = change({abc, chinese, other}, abc, shortcuts, select, post);
        assert(selects == 3 && sent.size() == 6);
        for (unsigned i = 0; i < 3; ++i) {
            assert(sent[i].kind == LD_KEY && sent[i].y && sent[5 - i].kind == LD_KEY && !sent[5 - i].y &&
                   sent[5 - i].x == sent[i].x);
        }
        assert(sent[0].x == 224 && sent[1].x == 226 && sent[2].x == 44);
        sent.clear();

        // Disabled, changed, malformed or unregistered shortcuts must not
        // type into the foreground editor. Use direct selection instead.
        auto customized = @{
            @"60" : @{@"enabled" : @NO},
            @"61" : @{@"enabled" : @YES, @"value" : @{@"parameters" : @[ @32, @49, @131072 ]}}
        };
        shortcuts = bindings(@[ controlSpace, next ], customized);
        assert(!shortcuts.previous && !shortcuts.next);
        assert(!bindings(@[ controlSpace ], @{@"60" : @42}).previous);
        assert(!bindings(@[], @{}).previous);
        assert(!bindings(@[ controlSpace ], @{}).next);
        assert(bindings(
                   @[ controlSpace ],
                   @{@"60" : @{@"enabled" : @YES, @"value" : @{@"parameters" : @[ @32, @49, @262144 ]}}})
                   .previous);
        changed = change({abc, chinese}, chinese, shortcuts, select, post);
        assert(selects == 4 && target == 0 && sent.empty());
        auto denied = change({abc, chinese}, abc, {}, [](size_t) { return false; }, post);
        assert(!strcmp(denied.status({}), "rejected") && !denied.pending());

        // Nothing is posted when there is no distinct enabled alternative.
        shortcuts = {true, true};
        assert(!strcmp(change({}, {}, shortcuts, select, post).status({}), "unavailable"));
        assert(!strcmp(change({abc}, abc, shortcuts, select, post).status({}), "no-alternative"));
        assert(
            !strcmp(change({chinese, alias}, alias, shortcuts, select, post).status({}), "no-alternative"));
        assert(!strcmp(change({abc, chinese}, {}, shortcuts, select, post).status({}), "unavailable"));
        assert(sent.empty() && selects == 4);

        // A delayed or missing OS acknowledgement must never post another
        // toggle. Resolve the original target again if the list reordered.
        auto retry = change({abc, chinese}, abc, shortcuts, select, post);
        assert(retry.recover({chinese, abc}, abc, select));
        assert(target == 0 && selects == 5 && sent.size() == 4);
        assert(!retry.recover({abc, chinese}, abc, select));
        assert(!strcmp(retry.status(chinese), "changed"));
        assert(!strcmp(retry.status(abc), "unchanged"));
        auto done = change({abc, chinese}, abc, shortcuts, select, post);
        assert(!done.recover({abc, chinese}, alias, select));
        assert(!done.recover({abc, chinese}, abc, select));
        auto removed = change({abc, chinese}, abc, shortcuts, select, post);
        assert(!removed.recover({abc, other}, abc, select));
        auto unknown = change({abc, chinese}, abc, shortcuts, select, post);
        assert(!unknown.recover({abc, chinese}, {}, select));
        auto direct = change({abc, chinese}, abc, {}, select, post);
        assert(!direct.recover({abc, chinese}, abc, select));
        assert(selects == 6 && sent.size() == 16);
        auto failed = change({abc, chinese}, abc, shortcuts, select, post);
        assert(!failed.recover({abc, chinese}, abc, [](size_t) { return false; }));
        assert(!strcmp(failed.status(abc), "rejected"));
        assert(!failed.recover({abc, chinese}, abc, select));
        assert(selects == 6 && sent.size() == 20);

        __block unsigned events = 0;
        auto center = NSNotificationCenter.defaultCenter;
        id observer = [center addObserverForName:resultNotification()
                                          object:nil
                                           queue:nil
                                      usingBlock:^(NSNotification* note) {
                                        assert(NSThread.isMainThread && !note.userInfo);
                                        assert([note.object isEqualToString:@"changed"]);
                                        ++events;
                                      }];
        notify(retry.status(chinese));
        [center removeObserver:observer];
        assert(events == 1);
        puts("PASS macOS IME selection, aliases, shortcuts, paired releases and change verification");
    }
}
