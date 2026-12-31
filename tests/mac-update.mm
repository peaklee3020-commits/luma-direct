// These are throwaway apps on a private test volume. No installed app or user vault is opened.
#include "../native/mac/update-install.hpp"
#include <cassert>
#include <cstdio>
using namespace luma::updates;
int main(int argc, char** argv) {
    @autoreleasepool {
        assert(argc == 5);
        auto path = [](const char* value) {
            return [NSURL fileURLWithPath:[NSString stringWithUTF8String:value]];
        };
        auto current = path(argv[1]), next = path(argv[2]), other = path(argv[3]);
        auto data = [NSData dataWithContentsOfURL:path(argv[4])];
        assert(data.length);
        const auto* p = static_cast<const uint8_t*>(data.bytes);
        luma::Bytes bytes(p, p + data.length);
        assert(sameIdentity(current, next));
        assert(!sameIdentity(current, other));
        Cancel stop{false};
        LDUpdateInfo info{};
        strcpy(info.version, "123.4.5");
        auto invalid = prepareMac(current, info, bytes, stop);
        assert(!invalid.prepared && invalid.failure == Failure::Identity);
        strcpy(info.version, "1.2.3");
        auto result = prepareMac(current, info, bytes, stop);
        assert(result.prepared);
        auto item = std::static_pointer_cast<MacPrepared>(result.prepared);
        assert([bundleValue(current, @"CFBundleVersion") isEqual:@"1"]);
        assert([bundleValue(item->staged, @"CFBundleVersion") isEqual:@"2"]);
        assert(!item->replace([](NSURL*) { return false; }));
        assert([bundleValue(current, @"CFBundleVersion") isEqual:@"1"]);
        assert(item->replace(
            [](NSURL* url) { return [bundleValue(url, @"CFBundleVersion") isEqual:@"2"] == YES; }));
        assert([bundleValue(current, @"CFBundleVersion") isEqual:@"2"]);
        assert(sameIdentity(current, next));
        puts("Mac verified mount, stage, wrong version, identity, rollback and replacement OK");
    }
}
