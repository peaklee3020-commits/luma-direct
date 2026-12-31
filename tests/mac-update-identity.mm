// This helper runs only inside two disposable signed apps. It never opens the
// default keychain, the Luma vault or system privacy databases.
#import <Foundation/Foundation.h>
#import <Security/Security.h>
#include <cstdio>
#include <cstring>
#include <unistd.h>

int main(int argc, char** argv) {
    @autoreleasepool {
        if (argc == 2 && !strcmp(argv[1], "--check-install"))
            return 0;
        if (argc != 3 || strcmp(argv[1], "--fixture"))
            return 2;
        const char* path = argv[2];
        const char password[] = "temporary-test-only";
        const char marker[] = "device-1 synthetic";
        const char service[] = "test.luma.upgrade";
        const char account[] = "test";
        SecKeychainSetUserInteractionAllowed(false);
        SecKeychainRef store = nullptr;
        OSStatus rc = 0;
        if (BUILD == 1) {
            rc = SecKeychainCreate(path, sizeof(password), password, false, nullptr, &store);
            if (rc == 0)
                rc = SecKeychainAddGenericPassword(store, sizeof(service) - 1, service, sizeof(account) - 1,
                                                   account, sizeof(marker), marker, nullptr);
        } else {
            if (access(path, F_OK) != 0)
                return 3;
            rc = SecKeychainOpen(path, &store);
            if (rc == 0)
                rc = SecKeychainUnlock(store, sizeof(password), password, true);
            UInt32 count = 0;
            void* value = nullptr;
            if (rc == 0)
                rc = SecKeychainFindGenericPassword(store, sizeof(service) - 1, service, sizeof(account) - 1,
                                                    account, &count, &value, nullptr);
            if (rc == 0 && (count != sizeof(marker) || memcmp(value, marker, count)))
                rc = errSecDecode;
            if (value)
                SecKeychainItemFreeContent(nullptr, value);
        }
        if (store)
            CFRelease(store);
        if (rc)
            fprintf(stderr, "Synthetic keychain error %d for test build %d\n", int(rc), BUILD);
        return rc ? 1 : 0;
    }
}
