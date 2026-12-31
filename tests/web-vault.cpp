// The production bridge receives an in-memory test double for every
// Keychain / registry operation. Never open a real credential store.
#include <cassert>
#include <cstdio>
#include <cstring>
static bool noWrite = false;
#if defined(_WIN32)
#include "../native/windows/platform.hpp"
#include <dpapi.h>
static std::vector<uint8_t> isolated;
static LSTATUS WINAPI mockGet(HKEY, LPCWSTR, LPCWSTR, DWORD, LPDWORD, PVOID out, LPDWORD length) {
    if (isolated.empty())
        return ERROR_FILE_NOT_FOUND;
    if (out) {
        if (*length < isolated.size())
            return ERROR_MORE_DATA;
        memcpy(out, isolated.data(), isolated.size());
    }
    *length = DWORD(isolated.size());
    return ERROR_SUCCESS;
}
static LSTATUS WINAPI mockSet(HKEY, LPCWSTR, LPCWSTR, DWORD kind, LPCVOID data, DWORD n) {
    if (noWrite)
        return ERROR_ACCESS_DENIED;
    assert(kind == REG_BINARY && n > 4 && memcmp(data, "LDV2", 4) != 0);
    auto start = static_cast<const uint8_t*>(data);
    isolated.assign(start, start + n);
    return ERROR_SUCCESS;
}
static LSTATUS WINAPI mockDelete(HKEY, LPCWSTR, LPCWSTR) {
    if (noWrite)
        return ERROR_ACCESS_DENIED;
    isolated.clear();
    return ERROR_SUCCESS;
}
#define LUMA_VAULT_TEST
#define RegGetValueW mockGet
#define RegSetKeyValueW mockSet
#define RegDeleteKeyValueW mockDelete
#include "../native/windows/access.cpp"
#undef RegGetValueW
#undef RegSetKeyValueW
#undef RegDeleteKeyValueW
static bool emptyStore() {
    return isolated.empty();
}
#else
#import <Foundation/Foundation.h>
#import <Security/Security.h>
static NSData* isolated;
static OSStatus mockCopy(CFDictionaryRef, CFTypeRef* out) {
    if (!isolated)
        return errSecItemNotFound;
    *out = CFBridgingRetain(isolated);
    return errSecSuccess;
}
static OSStatus mockAdd(CFDictionaryRef props, CFTypeRef*) {
    if (noWrite)
        return errSecAuthFailed;
    isolated = [((__bridge NSDictionary*)props)[(__bridge id)kSecValueData] copy];
    assert(isolated.length > 0);
    return errSecSuccess;
}
static OSStatus mockUpdate(CFDictionaryRef, CFDictionaryRef props) {
    if (!isolated)
        return errSecItemNotFound;
    return mockAdd(props, nullptr);
}
static OSStatus mockDelete(CFDictionaryRef) {
    if (noWrite)
        return errSecAuthFailed;
    isolated = nil;
    return errSecSuccess;
}
#define SecItemCopyMatching mockCopy
#define SecItemAdd mockAdd
#define SecItemUpdate mockUpdate
#define SecItemDelete mockDelete
#include "../native/mac/access.mm"
#undef SecItemCopyMatching
#undef SecItemAdd
#undef SecItemUpdate
#undef SecItemDelete
static bool emptyStore() {
    return !isolated;
}
#endif

static void verify() {
    using namespace luma;
    auto v = readVault();
    assert(v && emptyStore() && !enabled(v));
    assert(ld_web_add(v.get(), "浏览器只读", 1));
    assert(storeVault(v.get()) && !emptyStore());
    char token[65]{}, loaded[65]{}, cert[96]{}, renewed[96]{};
    assert(ld_web_token(v.get(), 0, token, sizeof token) == 64);
    assert(ld_web_fingerprint(v.get(), cert, sizeof cert) == 95);
    v = readVault();
    LDWebInfo row{};
    assert(v && !enabled(v) && ld_web_info(v.get(), 0, &row) && row.enabled && row.view_only);
    assert(!strcmp(row.name, "浏览器只读"));
    noWrite = true;
    auto candidate = copyVault(v);
    assert(ld_web_change(candidate.get(), 0, 3));
    assert(!commit(v, std::move(candidate)));
    noWrite = false;
    assert(ld_web_token(v.get(), 0, loaded, sizeof loaded) == 64 && !strcmp(loaded, token));
    assert(ld_vault_configure(v.get(), 1, "testing only"));
    assert(storeVault(v.get()));
    v = readVault();
    assert(v && enabled(v) && ld_vault_configure(v.get(), 0, ""));
    assert(ld_web_change(v.get(), 0, 2) && storeVault(v.get()));
    v = readVault();
    assert(v && !enabled(v) && ld_web_info(v.get(), 0, &row) && !row.enabled);
    assert(ld_web_change(v.get(), 0, 5) && storeVault(v.get()));
    v = readVault();
    assert(ld_web_fingerprint(v.get(), renewed, sizeof renewed) == 95 && strcmp(cert, renewed));
    assert(ld_web_token(v.get(), 0, loaded, sizeof loaded) == 64 && !strcmp(loaded, token));
    assert(ld_web_change(v.get(), 0, 4) && storeVault(v.get()) && emptyStore());
}
int main() {
#ifdef _WIN32
    verify();
    puts("PASS web-only credentials with Windows DPAPI and in-memory registry");
#else
    @autoreleasepool {
        verify();
    }
    puts("PASS web-only credentials with isolated macOS Keychain operations");
#endif
}
