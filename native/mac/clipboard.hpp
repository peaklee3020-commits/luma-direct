#pragma once
#include "../shared/access.hpp"
#include "clipboard-move.hpp"
#include "../shared/file-receipt.hpp"
#import <AppKit/AppKit.h>

namespace luma {
void resumeClipboardCache();
// Pasteboard access stays on the main thread. Image conversion never runs
// inside a display, capture or main-thread callback.
class MacClipboard : public std::enable_shared_from_this<MacClipboard> {
    NSPasteboard* board;
    Connection link;
    NSInteger version;
    uint32_t epoch;
    filemove::Receipt<filemove::MoveWitness> receipt;
    enum class Selection { None, Copy, Move };
    Selection selection = Selection::None;
    bool converting = false;
    std::function<pid_t()> finderTarget;
    pid_t cutFinder = 0;
    NSInteger cutVersion = 0;
    Clock::time_point cutExpiry{};
    bool finderCommand(int key);
    void sendChange(bool asMove = false);
    bool commit(NSArray<NSPasteboardItem*>* items);
    void receiveImage(NSData*, uint32_t);

  public:
    MacClipboard(Connection c, NSPasteboard* pb, bool registerFolders = true);
    bool readDenied() const;
    void connectFinder(std::function<pid_t()> target);
    bool prepareMove();
    void tick();
};
} // namespace luma
