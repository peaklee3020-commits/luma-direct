#import <Foundation/Foundation.h>
#import <Security/Security.h>
#include "../shared/access.hpp"
namespace luma {
static NSMutableDictionary* vaultQuery() {
    return [@{
        (__bridge id)kSecClass : (__bridge id)kSecClassGenericPassword,
        (__bridge id)kSecAttrService : @"direct.luma.desktop.access.v2",
        (__bridge id)kSecAttrAccount : @"Local device"
    } mutableCopy];
}
Vault readVault() {
    auto q = vaultQuery();
    q[(__bridge id)kSecReturnData] = @YES;
    q[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
    CFTypeRef result = nullptr;
    auto status = SecItemCopyMatching((__bridge CFDictionaryRef)q, &result);
    if (status == errSecItemNotFound)
        return Vault(ld_vault_open(nullptr, 0));
    if (status != errSecSuccess || !result)
        return {};
    NSData* data = CFBridgingRelease(result);
    if (!data.length)
        return {};
    return Vault(ld_vault_open((const uint8_t*)data.bytes, data.length));
}
bool storeVault(const LDVault* vault) {
    auto q = vaultQuery();
    uint8_t label[280];
    LDWebInfo first{};
    if (!ld_vault_flags(vault) && !ld_vault_label(vault, 0, label, sizeof(label)) &&
        !ld_web_info(vault, 0, &first)) {
        auto status = SecItemDelete((__bridge CFDictionaryRef)q);
        return status == errSecSuccess || status == errSecItemNotFound;
    }
    SecretBuffer buf;
    auto len = ld_vault_encode(vault, buf.data, sizeof(buf.data));
    if (!len)
        return false;
    NSData* value = [NSData dataWithBytesNoCopy:buf.data length:len freeWhenDone:NO];
    NSDictionary* attrs = @{(__bridge id)kSecValueData : value};
    auto status = SecItemUpdate((__bridge CFDictionaryRef)q, (__bridge CFDictionaryRef)attrs);
    if (status == errSecItemNotFound) {
        q[(__bridge id)kSecAttrLabel] = @"Luma Direct · 访问凭据";
        q[(__bridge id)kSecValueData] = value;
        status = SecItemAdd((__bridge CFDictionaryRef)q, nullptr);
    }
    return status == errSecSuccess;
}
} // namespace luma
