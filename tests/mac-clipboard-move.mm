#include "../native/mac/clipboard-move.hpp"
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using namespace luma::filemove;
static fs::path root;

// The executable never asks macOS for the current user's Trash.
static bool outsideMockTrash(NSURL* url) {
    NSURL* trash = [NSURL fileURLWithFileSystemRepresentation:(root / "Mock Trash").c_str()
                                                  isDirectory:YES
                                                relativeToURL:nil];
    NSURLRelationship relation{};
    return [NSFileManager.defaultManager getRelationship:&relation
                                        ofDirectoryAtURL:trash
                                             toItemAtURL:url
                                                   error:nil] &&
           relation == NSURLRelationshipOther;
}
using Watch = detail::Witness<outsideMockTrash>;

static bool recycleDuringCheck(NSURL* url) {
    fs::rename(url.fileSystemRepresentation, root / ".Trash" / "raced");
    return true;
}

int main(int argc, char** argv) {
    @autoreleasepool {
        assert(argc == 2);
        root = fs::canonical(argv[1]);
        assert(fs::is_empty(root));
        const auto cache = root / "Luma Direct";
        const auto batch = cache / "Luma-1234567890abcdef12345678";
        const auto files = batch / "Files";
        const auto dest = root / "Luma Direct output";
        for (auto& path : {files, dest, root / "Mock Trash", root / ".Trash", root / ".Trashes" / "501"})
            fs::create_directories(path);
        auto make = [&](const char* leaf) {
            auto path = files / leaf;
            assert(!fs::exists(path));
            assert(std::ofstream(path) << "generated data");
            return path;
        };
        const auto a = make("中文 file.txt");
        const auto folder = files / "folder";
        fs::create_directory(folder);
        assert(std::ofstream(folder / "subitem") << "generated data");
        Watch watch;
        assert(!watch.completed() && !watch.begin({}));
        assert(!watch.begin({a.string(), a.string()}));
        assert(!watch.begin({"relative"}));
        assert(!watch.begin({a.string() + std::string("\0tail", 5)}));
        assert(!watch.begin({(folder / "subitem").string()}));
        fs::create_symlink(a, files / "alias");
        assert(!watch.begin({(files / "alias").string()}));
        MoveWitness production;
        assert(production.begin({a.string()}) && !production.completed());
        production.clear();
        auto other = cache / "Luma-1234567890abcdef12345679" / "Files";
        fs::create_directories(other);
        assert(std::ofstream(other / "other") << "unrelated");
        assert(!watch.begin({a.string(), (other / "other").string()}));
        assert(!watch.begin({(other / ".." / "Files" / "other").string()}));
        assert(watch.begin({a.string(), folder.string()}));
        assert(!watch.completed());
        fs::copy_file(a, dest / "copy");
        fs::rename(a, dest / "renamed");
        assert(!watch.completed());
        fs::rename(folder, dest / "folder");
        assert(watch.completed());
        watch.clear();
        watch.clear();
        assert(!watch.completed());

        for (const auto& dir :
             {files, other, cache, root / ".Trash", root / ".Trashes" / "501", root / "Mock Trash"}) {
            auto item = make("blocked");
            assert(watch.begin({item.string()}));
            fs::rename(item, dir / "relocated");
            assert(!watch.completed());
        }
        auto copied = make("copied");
        assert(watch.begin({copied.string()}));
        fs::copy_file(copied, dest / "copied");
        assert(!watch.completed());
        fs::remove(copied); // Synthetic copy + unlink is never a same-vnode rename.
        assert(!watch.completed());
        auto linked = make("linked");
        assert(watch.begin({linked.string()}));
        fs::create_hard_link(linked, dest / "link");
        fs::remove(linked);
        assert(!watch.completed());
        auto replaced = make("replaced");
        assert(watch.begin({replaced.string()}));
        fs::rename(replaced, dest / "replaced");
        make("replaced");
        assert(!watch.completed());
        auto removed = make("removed");
        assert(watch.begin({removed.string()}));
        fs::rename(removed, dest / "removed");
        fs::remove(dest / "removed");
        assert(!watch.completed());
        auto stale = make("stale");
        assert(watch.begin({stale.string()}));
        assert(!watch.begin({(files / "absent").string()}));
        fs::rename(stale, dest / "stale");
        assert(!watch.completed());
        auto raced = make("raced");
        detail::Witness<recycleDuringCheck> changing;
        assert(changing.begin({raced.string()}));
        fs::rename(raced, dest / "raced");
        assert(!changing.completed());
        std::vector<std::string> numerous;
        for (int i = 0; i < 65; ++i)
            numerous.push_back(make(("many-" + std::to_string(i)).c_str()).string());
        assert(watch.begin(numerous));
        for (auto& file : numerous)
            fs::rename(file, dest / fs::path(file).filename());
        assert(watch.completed());
        watch.clear();
        auto parent = make("parent");
        assert(watch.begin({parent.string()}));
        fs::rename(files, dest / "whole tree");
        fs::create_directory(files);
        assert(!watch.completed());
        auto item = make("reset");
        for (int i = 0; i < 512; ++i)
            assert(watch.begin({item.string()}));
        watch.clear();
        fs::rename(item, dest / "reset");
        assert(!watch.completed());
        puts("PASS Mac file move witnesses: all roots, cache, Trash, aliases, replacement and lifecycle");
    }
}
