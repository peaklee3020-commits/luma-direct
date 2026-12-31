#pragma once
// Execute the native serialization and error paths against a private in-memory
// Security.framework substitute. No login keychain items are read or changed.
#import <Security/Security.h>
#include "../native/shared/access.hpp"
namespace test_keychain {
inline NSData* contents = nil;
inline bool denied = false;
inline dispatch_semaphore_t holdRead = nil;
inline dispatch_semaphore_t readStarted = nil;
inline dispatch_semaphore_t readFinished = nil;
inline NSDictionary* query(CFDictionaryRef ref) {
    NSDictionary* q = (__bridge NSDictionary*)ref;
    assert([q[(__bridge id)kSecClass] isEqual:(__bridge id)kSecClassGenericPassword]);
    assert([q[(__bridge id)kSecAttrService] isEqual:@"direct.luma.desktop.access.v2"]);
    assert([q[(__bridge id)kSecAttrAccount] isEqual:@"Local device"]);
    return q;
}
inline OSStatus load(CFDictionaryRef ref, CFTypeRef* result) {
    if (holdRead) {
        assert(!NSThread.isMainThread);
        dispatch_semaphore_signal(readStarted);
        assert(dispatch_semaphore_wait(holdRead, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC)) == 0);
        dispatch_semaphore_signal(readFinished);
        return errSecInteractionNotAllowed;
    }
    auto q = query(ref);
    assert([q[(__bridge id)kSecReturnData] boolValue]);
    assert([q[(__bridge id)kSecMatchLimit] isEqual:(__bridge id)kSecMatchLimitOne]);
    if (denied)
        return errSecInteractionNotAllowed;
    if (!contents)
        return errSecItemNotFound;
    *result = CFBridgingRetain(contents);
    return errSecSuccess;
}
inline OSStatus save(NSDictionary* attrs) {
    NSData* d = attrs[(__bridge id)kSecValueData];
    assert(d.length > 0);
    contents = [NSData dataWithBytes:d.bytes length:d.length];
    return errSecSuccess;
}
inline OSStatus add(CFDictionaryRef ref, CFTypeRef* out) {
    assert(!out);
    auto q = query(ref);
    if (denied)
        return errSecInteractionNotAllowed;
    if (contents)
        return errSecDuplicateItem;
    return save(q);
}
inline OSStatus update(CFDictionaryRef ref, CFDictionaryRef data) {
    query(ref);
    if (denied)
        return errSecInteractionNotAllowed;
    if (!contents)
        return errSecItemNotFound;
    return save((__bridge NSDictionary*)data);
}
inline OSStatus remove(CFDictionaryRef ref) {
    query(ref);
    if (denied)
        return errSecInteractionNotAllowed;
    if (!contents)
        return errSecItemNotFound;
    contents = nil;
    return errSecSuccess;
}
} // namespace test_keychain
#define SecItemCopyMatching test_keychain::load
#define SecItemAdd test_keychain::add
#define SecItemUpdate test_keychain::update
#define SecItemDelete test_keychain::remove
#include "../native/mac/access.mm"
#undef SecItemCopyMatching
#undef SecItemAdd
#undef SecItemUpdate
#undef SecItemDelete
