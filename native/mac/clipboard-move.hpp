#pragma once
#import <Foundation/Foundation.h>
#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <limits.h>
#include <memory>
#include <set>
#include <string>
#include <strings.h>
#include <sys/event.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace luma::filemove {
namespace detail {
namespace fs = std::filesystem;

inline bool outsideSystemTrash(NSURL* url) {
    NSURLRelationship relation{};
    return [NSFileManager.defaultManager getRelationship:&relation
                                             ofDirectory:NSTrashDirectory
                                                inDomain:0
                                             toItemAtURL:url
                                                   error:nil] &&
           relation == NSURLRelationshipOther;
}

// Track the actual received roots. Mere disappearance, clipboard replacement
// and cross-volume copy + delete cannot establish a successful native move.
template <bool (*outsideTrash)(NSURL*)> class Witness {
    struct Item {
        std::string leaf, destination;
        int fd = -1;
        bool directory = false, renamed = false;
    };
    struct Batch {
        fs::path base, files;
        int queue = -1, directory = -1;
        std::vector<Item> items;
        std::vector<struct kevent> events;
        size_t renamed = 0;
        ~Batch() {
            if (queue >= 0)
                close(queue);
            if (directory >= 0)
                close(directory);
            for (auto& item : items)
                if (item.fd >= 0)
                    close(item.fd);
        }
    };
    std::unique_ptr<Batch> batch;

    int changes() {
        const timespec now{};
        const int count =
            kevent(batch->queue, nullptr, 0, batch->events.data(), int(batch->events.size()), &now);
        for (int i = 0; i < count; ++i) {
            auto& e = batch->events[i];
            if ((e.flags & (EV_EOF | EV_ERROR)) || e.fflags != NOTE_RENAME) {
                clear();
                return -1;
            }
            auto& item = *static_cast<Item*>(e.udata);
            if (!std::exchange(item.renamed, true))
                ++batch->renamed;
        }
        return count;
    }

    static bool valid(const std::string& path) {
        return !path.empty() && path[0] == '/' && path.size() < PATH_MAX &&
               path.find('\0') == std::string::npos && fs::path(path).lexically_normal().native() == path &&
               [[NSString alloc] initWithBytes:path.data() length:path.size() encoding:NSUTF8StringEncoding];
    }
    static bool same(int fd, const char* path) {
        struct stat held{}, named{};
        return !fstat(fd, &held) && (S_ISDIR(held.st_mode) ? held.st_nlink : held.st_nlink == 1) &&
               !lstat(path, &named) && held.st_dev == named.st_dev && held.st_ino == named.st_ino;
    }
    static bool moved(Item& item, NSURL* cache) {
        char path[PATH_MAX]{};
        if (fcntl(item.fd, F_GETPATH, path) < 0 || path[0] != '/' || !same(item.fd, path))
            return false;
        // Finder may move files into a per-volume Trash. Handle its known
        // names even on a volume whose Trash is not available to this user.
        for (const auto& part : fs::path(path))
            if (!strcasecmp(part.c_str(), ".Trash") || !strcasecmp(part.c_str(), ".Trashes"))
                return false;
        item.destination = path;
        NSURL* url =
            [NSURL fileURLWithFileSystemRepresentation:path isDirectory:item.directory relativeToURL:nil];
        NSURLRelationship relation{};
        return url &&
               [NSFileManager.defaultManager getRelationship:&relation
                                            ofDirectoryAtURL:cache
                                                 toItemAtURL:url
                                                       error:nil] &&
               relation == NSURLRelationshipOther && outsideTrash(url);
    }

  public:
    void clear() { batch.reset(); }

    bool begin(const std::vector<std::string>& utf8Paths) {
        clear();
        if (utf8Paths.empty() || utf8Paths.size() > 4096 || !valid(utf8Paths.front()))
            return false;
        auto next = std::make_unique<Batch>();
        next->files = fs::path(utf8Paths.front()).parent_path();
        next->base = next->files.parent_path().parent_path();
        auto token = next->files.parent_path().filename().string();
        if (next->base.filename() != "Luma Direct" || next->files.filename() != "Files" ||
            !token.starts_with("Luma-") || token.size() != 29 ||
            token.find_first_not_of("0123456789abcdef", 5) != std::string::npos)
            return false;
        // Keep headroom for the running stream even on low descriptor limits.
        struct rlimit limit{};
        if (getrlimit(RLIMIT_NOFILE, &limit) || utf8Paths.size() + 32 >= limit.rlim_cur)
            return false;
        constexpr int flags = O_EVTONLY | O_CLOEXEC | O_NOFOLLOW;
        int base = open(next->base.c_str(), flags | O_DIRECTORY);
        if (base < 0)
            return false;
        next->directory =
            openat(base, (token + "/Files").c_str(), O_EVTONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW_ANY);
        close(base);
        if (next->directory < 0 || (next->queue = kqueue()) < 0 || fcntl(next->queue, F_SETFD, FD_CLOEXEC))
            return false;
        std::set<std::pair<dev_t, ino_t>> seen;
        next->items.reserve(utf8Paths.size()); // Stable addresses for kevent's udata.
        next->events.resize(utf8Paths.size());
        for (const auto& path : utf8Paths) {
            if (!valid(path) || fs::path(path).parent_path() != next->files)
                return false;
            auto& item = next->items.emplace_back();
            item.leaf = fs::path(path).filename().string();
            if (item.leaf.empty())
                return false;
            item.fd = openat(next->directory, item.leaf.c_str(), flags);
            struct stat info{};
            if (item.fd < 0 || rlim_t(item.fd) + 32 >= limit.rlim_cur || fstat(item.fd, &info) ||
                !(S_ISDIR(info.st_mode) || (S_ISREG(info.st_mode) && info.st_nlink == 1)) ||
                !seen.emplace(info.st_dev, info.st_ino).second)
                return false;
            struct kevent event{};
            unsigned mask = NOTE_RENAME | NOTE_DELETE | NOTE_REVOKE;
            item.directory = S_ISDIR(info.st_mode);
            if (!item.directory)
                mask |= NOTE_LINK;
            EV_SET(&event, item.fd, EVFILT_VNODE, EV_ADD | EV_CLEAR, mask, 0, &item);
            if (kevent(next->queue, &event, 1, nullptr, 0, nullptr))
                return false;
        }
        batch = std::move(next);
        return true;
    }

    bool completed() {
        if (!batch || changes() < 0 || batch->renamed != batch->items.size())
            return false;
        if (!same(batch->directory, batch->files.c_str()))
            return false;
        NSURL* cache =
            [NSURL fileURLWithFileSystemRepresentation:batch->base.c_str() isDirectory:YES relativeToURL:nil];
        if (!cache)
            return false;
        for (auto& item : batch->items) {
            @autoreleasepool {
                if (!moved(item, cache))
                    return false;
            }
        }
        // A destination or its parent may move again while the other URLs
        // are checked. Recheck paths and reject any intervening vnode event.
        for (const auto& item : batch->items) {
            struct stat st{};
            if (fstatat(batch->directory, item.leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW) != -1 ||
                errno != ENOENT || !same(item.fd, item.destination.c_str()))
                return false;
        }
        return same(batch->directory, batch->files.c_str()) && changes() == 0;
    }
};
} // namespace detail
class MoveWitness final : public detail::Witness<detail::outsideSystemTrash> {};
} // namespace luma::filemove
