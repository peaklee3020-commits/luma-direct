#pragma once
#include "../shared/keyboard.hpp"
#import <Carbon/Carbon.h>
#import <Foundation/Foundation.h>
#include <atomic>
#include <memory>
#include <utility>
#include <vector>

namespace luma::ime {
inline NSNotificationName resultNotification() {
    return @"LumaInputSourceResult";
}
inline void notify(const char* status) {
    [NSNotificationCenter.defaultCenter postNotificationName:resultNotification()
                                                      object:[NSString stringWithUTF8String:status]];
}
// An IME may expose a mode under more than one source ID. A mode ID
// alone is not unique across different vendors.
struct Source {
    NSString* identifier = nil;
    NSString* bundle = nil;
    NSString* mode = nil;
    bool same(const Source& other) const {
        if (mode.length && other.mode.length) {
            if (![mode isEqualToString:other.mode])
                return false;
            if (bundle.length && other.bundle.length)
                return [bundle isEqualToString:other.bundle];
        }
        return identifier.length && [identifier isEqualToString:other.identifier];
    }
};
struct Bindings {
    bool previous = false, next = false;
};
// Carbon reports which chords the system currently owns, but not their
// actions. Reject a disabled/remapped input-source action even when some
// other system feature has claimed its default chord.
inline Bindings bindings(NSArray* registered, NSDictionary* overrides) {
    auto enabled = [&](NSString* key, unsigned modifiers, CGEventFlags flags) {
        id setting = overrides[key];
        if (setting) {
            if (![setting isKindOfClass:NSDictionary.class] || ![setting[@"enabled"] isEqual:@YES])
                return false;
            id value = setting[@"value"];
            if (![value isKindOfClass:NSDictionary.class])
                return false;
            id params = value[@"parameters"];
            if (![params isKindOfClass:NSArray.class] || [params count] < 3 ||
                ![params[1] isEqual:@(kVK_Space)] || ![params[2] isEqual:@(flags)])
                return false;
        }
        for (NSDictionary* hotkey in registered)
            if ([hotkey[(__bridge NSString*)kHISymbolicHotKeyEnabled] isEqual:@YES] &&
                [hotkey[(__bridge NSString*)kHISymbolicHotKeyCode] isEqual:@(kVK_Space)] &&
                [hotkey[(__bridge NSString*)kHISymbolicHotKeyModifiers] isEqual:@(modifiers)])
                return true;
        return false;
    };
    return {enabled(@"60", controlKey, kCGEventFlagMaskControl),
            enabled(@"61", controlKey | optionKey, kCGEventFlagMaskControl | kCGEventFlagMaskAlternate)};
}
struct Result {
    Source before;
    const char* failure = nullptr;
    Source target{};
    bool pending() const { return !failure; }
    const char* status(const Source& after) const {
        if (failure)
            return failure;
        if (!after.identifier.length)
            return "unavailable";
        return before.same(after) ? "unchanged" : "changed";
    }
    // Only a shortcut can fall back. Consume the original target even if
    // it has disappeared or a switch has already taken place. Setting a
    // fixed source is idempotent, in contrast to sending a second toggle.
    template <class Select> bool recover(const std::vector<Source>& list, const Source& now, Select select) {
        auto goal = std::exchange(target, Source{});
        if (!goal.identifier.length || !now.identifier.length || !before.same(now))
            return false;
        for (size_t i = 0; i < list.size(); ++i) {
            if (!goal.same(list[i]) || now.same(list[i]))
                continue;
            if (select(i))
                return true;
            failure = "rejected";
            break;
        }
        return false;
    }
};
// Post exactly one system chord to the foreground app, or use TIS when
// the default shortcut is unavailable. Never toggle again on a delayed
// or missing acknowledgement.
template <class Select, class Post>
inline Result change(const std::vector<Source>& list, const Source& current, Bindings shortcuts,
                     Select select, Post post) {
    size_t index = 0;
    while (index < list.size() && !list[index].same(current))
        ++index;
    if (index == list.size() || !current.identifier.length)
        return {current, "unavailable"};
    auto alternative = [&](size_t i) { return list[i].identifier.length && !list[i].same(current); };
    Source goal;
    if (!cycleInputSource(list.size(), index, [&](size_t i) {
            if (!alternative(i))
                return false;
            goal = list[i];
            return true;
        }))
        return {current, "no-alternative"};
    if (list.size() == 2 && shortcuts.previous) {
        for (auto key : inputSourceKeys(LD_MAC))
            post(key);
    } else if (shortcuts.next) {
        // Control+Option+Space cycles all sources, including a third IME.
        constexpr auto chord = inputSourceKeys(LD_MAC);
        post(chord[0]);
        post(LDInput{LD_KEY, 226, 1});
        post(chord[1]);
        post(chord[2]);
        post(LDInput{LD_KEY, 226, 0});
        post(chord[3]);
    } else {
        bool ok = cycleInputSource(list.size(), index, [&](size_t i) { return alternative(i) && select(i); });
        return {current, ok ? nullptr : "rejected"};
    }
    return {current, nullptr, goal};
}
// The generation belongs to the shared desktop. Advancing it invalidates
// any pending action without keeping a closed connection alive.
template <class Link>
inline auto activeRequest(const std::shared_ptr<Link>& link, std::atomic<uint64_t>& generation) {
    return [weak = std::weak_ptr<Link>(link), ticket = ++generation, &generation] {
        auto session = weak.lock();
        return ticket == generation && session && !session->stop;
    };
}
// Keep both checks off the critical input path. Only the first can select
// a source. The second only observes the result of that exact selection.
template <class Active, class Schedule, class Focused, class Read, class Report>
inline void verify(Result result, Active active, Schedule schedule, Focused focused, Read read,
                   Report report) {
    if (!active())
        return;
    if (!result.pending()) {
        report(result.status({}));
        return;
    }
    schedule([=] {
        if (!active())
            return;
        auto after = read();
        auto attempt = result;
        auto select = [&](size_t i) { return active() && after.select(i); };
        if (focused() && attempt.recover(after.list, after.current, select)) {
            schedule([=] {
                if (active())
                    report(attempt.status(read().current));
            });
        } else if (active()) {
            report(attempt.status(after.current));
        }
    });
}
} // namespace luma::ime
