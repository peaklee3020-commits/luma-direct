#pragma once
#import <Foundation/Foundation.h>
#import <Security/Security.h>
#include "../shared/update.hpp"
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

namespace luma::updates {
inline NSString* bundleValue(NSURL* app, NSString* key) {
    // Do not use NSBundle's path cache across the atomic exchange.
    NSDictionary* info =
        [NSDictionary dictionaryWithContentsOfURL:[app URLByAppendingPathComponent:@"Contents/Info.plist"]
                                            error:nil];
    id value = info[key];
    return [value isKindOfClass:NSString.class] ? value : nil;
}

inline bool sameIdentity(NSURL* current, NSURL* next) {
    // Require the installed application's signing identity, not just the bundle ID.
    // Self-signed releases pin a certificate. Developer ID uses Apple's standard team requirement.
    SecStaticCodeRef before = nullptr, after = nullptr;
    SecRequirementRef requirement = nullptr;
    const auto strict = SecCSFlags(kSecCSStrictValidate | kSecCSCheckAllArchitectures);
    bool ok =
        [bundleValue(current, @"CFBundleIdentifier") isEqual:@"direct.luma.desktop"] &&
        [bundleValue(next, @"CFBundleIdentifier") isEqual:@"direct.luma.desktop"] &&
        [bundleValue(next, @"CFBundleExecutable") isEqual:@"LumaDirect"] &&
        SecStaticCodeCreateWithPath((__bridge CFURLRef)current, kSecCSDefaultFlags, &before) ==
            errSecSuccess &&
        SecStaticCodeCreateWithPath((__bridge CFURLRef)next, kSecCSDefaultFlags, &after) == errSecSuccess &&
        SecStaticCodeCheckValidity(before, strict, nullptr) == errSecSuccess &&
        SecCodeCopyDesignatedRequirement(before, kSecCSDefaultFlags, &requirement) == errSecSuccess &&
        SecStaticCodeCheckValidity(after, strict, requirement) == errSecSuccess;
    // Also reject a signature that changes the app's future identity (or is ad hoc).
    SecRequirementRef reverse = nullptr;
    CFDictionaryRef signing = nullptr;
    if (ok) {
        ok = SecCodeCopyDesignatedRequirement(after, kSecCSDefaultFlags, &reverse) == errSecSuccess &&
             SecStaticCodeCheckValidity(before, strict, reverse) == errSecSuccess &&
             SecCodeCopySigningInformation(after, kSecCSSigningInformation, &signing) == errSecSuccess;
        if (ok) {
            NSDictionary* detail = (__bridge NSDictionary*)signing;
            ok = [detail[(__bridge NSString*)kSecCodeInfoCertificates] count] > 0;
        }
    }
    if (signing)
        CFRelease(signing);
    if (reverse)
        CFRelease(reverse);
    if (requirement)
        CFRelease(requirement);
    if (after)
        CFRelease(after);
    if (before)
        CFRelease(before);
    return ok;
}

inline bool offlineTask(NSString* executable, NSArray<NSString*>* arguments, unsigned seconds) {
    NSTask* task = [NSTask new];
    task.executableURL = [NSURL fileURLWithPath:executable];
    task.arguments = arguments;
    task.standardInput = NSFileHandle.fileHandleWithNullDevice;
    task.standardOutput = NSFileHandle.fileHandleWithNullDevice;
    task.standardError = NSFileHandle.fileHandleWithNullDevice;
    if (![task launchAndReturnError:nil])
        return false;
    auto deadline = Clock::now() + std::chrono::seconds(seconds);
    while (task.running && Clock::now() < deadline)
        usleep(50000);
    if (task.running) {
        [task terminate];
        return false;
    }
    return task.terminationReason == NSTaskTerminationReasonExit && task.terminationStatus == 0;
}

struct PrivateDir {
    NSURL* folder = nil;
    bool create(NSURL* parent) {
        auto path = [parent
            URLByAppendingPathComponent:[@".luma-update-" stringByAppendingString:NSUUID.UUID.UUIDString]
                            isDirectory:YES];
        if (mkdir(path.fileSystemRepresentation, 0700))
            return false;
        folder = path;
        return true;
    }
    void remove() {
        @autoreleasepool {
            if (folder)
                [NSFileManager.defaultManager removeItemAtURL:folder error:nil];
            folder = nil;
        }
    }
    ~PrivateDir() { remove(); }
};

struct MacPrepared final : Prepared {
    PrivateDir work;
    NSURL* current = nil;
    NSURL* staged = nil;
    NSString* version = nil;
    bool replace(const std::function<bool(NSURL*)>& launch) {
        if (!sameIdentity(current, staged) ||
            ![bundleValue(staged, @"CFBundleShortVersionString") isEqual:version])
            return false;
        auto swap = [this] {
            return renamex_np(current.fileSystemRepresentation, staged.fileSystemRepresentation,
                              RENAME_SWAP) == 0;
        };
        if (!swap())
            return false;
        if (!launch(current)) {
            if (!swap())
                work.folder = nil; // If recovery itself fails, preserve the backup.
            return false;
        }
        work.remove();
        return true;
    }
};

inline Staged prepareMac(NSURL* current, const LDUpdateInfo& info, const Bytes& bytes, const Cancel& cancel) {
    @autoreleasepool {
        auto item = std::make_shared<MacPrepared>();
        auto manager = NSFileManager.defaultManager;
        struct stat original{};
        if (![current.pathExtension isEqual:@"app"] || lstat(current.fileSystemRepresentation, &original) ||
            !S_ISDIR(original.st_mode) || cancel ||
            !item->work.create(current.URLByDeletingLastPathComponent))
            return {nullptr, Failure::Location};
        item->current = current;
        item->staged = [item->work.folder URLByAppendingPathComponent:@"Luma Direct.app" isDirectory:YES];
        item->version = [NSString stringWithUTF8String:info.version];
        PrivateDir temp;
        if (!temp.create(manager.temporaryDirectory))
            return {nullptr, Failure::Location};
        auto disk = [temp.folder URLByAppendingPathComponent:@"update.dmg"];
        auto mount = [temp.folder URLByAppendingPathComponent:@"disk" isDirectory:YES];
        auto data = [NSData dataWithBytesNoCopy:const_cast<uint8_t*>(bytes.data())
                                         length:bytes.size()
                                   freeWhenDone:NO];
        if (![data writeToURL:disk options:NSDataWritingWithoutOverwriting error:nil] ||
            mkdir(mount.fileSystemRepresentation, 0700))
            return {nullptr, Failure::Location};
        if (cancel || !offlineTask(@"/usr/bin/hdiutil",
                                   @[
                                       @"attach", @"-readonly", @"-nobrowse", @"-noautoopen", @"-mountpoint",
                                       mount.path, disk.path
                                   ],
                                   90))
            return {nullptr, Failure::Install};
        auto source = [mount URLByAppendingPathComponent:@"Luma Direct.app" isDirectory:YES];
        bool copied = !cancel && [manager copyItemAtURL:source toURL:item->staged error:nil];
        if (!offlineTask(@"/usr/bin/hdiutil", @[ @"detach", mount.path ], 25) &&
            !offlineTask(@"/usr/bin/hdiutil", @[ @"detach", @"-force", mount.path ], 15)) {
            // Never recursively clean a mount that could still be attached.
            temp.folder = nil;
            return {nullptr, Failure::Install};
        }
        if (!copied)
            return {nullptr, Failure::Location};
        if (![bundleValue(item->staged, @"CFBundleShortVersionString") isEqual:item->version] ||
            !sameIdentity(current, item->staged))
            return {nullptr, Failure::Identity};
        auto binary = [item->staged URLByAppendingPathComponent:@"Contents/MacOS/LumaDirect"];
        if (cancel || !offlineTask(binary.path, @[ @"--check-install" ], 25))
            return {nullptr, Failure::Install};
        return {item};
    }
}

inline Staged stageMac(const LDUpdateInfo& info, const Bytes& bytes, const Hash&, const Cancel& cancel) {
    @autoreleasepool {
        return prepareMac(NSBundle.mainBundle.bundleURL, info, bytes, cancel);
    }
}

inline bool relaunchMac(NSURL* installed) {
    NSTask* task = [NSTask new];
    task.executableURL = [installed URLByAppendingPathComponent:@"Contents/MacOS/LumaDirect"];
    task.arguments = @[ @"--relaunch-after-update", @(getpid()).stringValue ];
    task.standardInput = NSFileHandle.fileHandleWithNullDevice;
    task.standardOutput = NSFileHandle.fileHandleWithNullDevice;
    task.standardError = NSFileHandle.fileHandleWithNullDevice;
    return [task launchAndReturnError:nil];
}
} // namespace luma::updates
