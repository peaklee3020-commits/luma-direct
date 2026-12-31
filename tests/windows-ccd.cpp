// Use the actual Windows union and bitfield layout, without accessing a
// display. The build script rejects imports of the real display APIs.
#define NOMINMAX
#include <windows.h>
#include <cassert>
#include <cstdio>
#include <cwchar>
static LONG fixtureDevice(DISPLAYCONFIG_DEVICE_INFO_HEADER* header) {
    assert(header && header->type == DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME);
    auto* info = reinterpret_cast<DISPLAYCONFIG_TARGET_DEVICE_NAME*>(header);
    std::wcscpy(info->monitorDevicePath, header->id == 4 ? L"panel" : L"portrait");
    return ERROR_SUCCESS;
}
#define DisplayConfigGetDeviceInfo fixtureDevice
#include "../native/windows/primary-desktop-win.hpp"
#undef DisplayConfigGetDeviceInfo

using namespace luma::vdd;
using namespace luma::vdd::ccd;
namespace {
void output(Snapshot& old, bool main, bool aware) {
    Path path{};
    path.flags = DISPLAYCONFIG_PATH_ACTIVE | (aware ? DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE : 0);
    path.sourceInfo.adapterId = path.targetInfo.adapterId = LUID{7, -1};
    path.sourceInfo.id = main ? 0 : 1;
    path.targetInfo.id = main ? 4 : 5;
    path.targetInfo.targetAvailable = TRUE;
    path.targetInfo.rotation = main ? DISPLAYCONFIG_ROTATION_IDENTITY : DISPLAYCONFIG_ROTATION_ROTATE90;
    path.targetInfo.refreshRate = {main ? 60u : 75u, 1};
    Entry source{}, target{};
    source.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
    source.adapterId = target.adapterId = path.sourceInfo.adapterId;
    source.id = path.sourceInfo.id;
    source.sourceMode.width = main ? 1920 : 1080;
    source.sourceMode.height = main ? 1080 : 1920;
    source.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
    source.sourceMode.position = {main ? 0 : 1920, 0};
    target.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
    target.id = path.targetInfo.id;
    target.targetMode.targetVideoSignalInfo.activeSize = {1920, 1080};
    auto src = UINT32(old.modes.size());
    old.modes.push_back(source);
    old.modes.push_back(target);
    if (aware) {
        path.sourceInfo.cloneGroupId = DISPLAYCONFIG_PATH_CLONE_GROUP_INVALID;
        path.sourceInfo.sourceModeInfoIdx = src;
        path.targetInfo.targetModeInfoIdx = src + 1;
        path.targetInfo.desktopModeInfoIdx = src + 2;
        Entry image{};
        image.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_DESKTOP_IMAGE;
        image.id = path.sourceInfo.id;
        image.adapterId = path.sourceInfo.adapterId;
        old.modes.push_back(image);
    } else {
        path.sourceInfo.modeInfoIdx = src;
        path.targetInfo.modeInfoIdx = src + 1;
    }
    old.paths.push_back(path);
}
void check(bool mainAware, bool sideAware, bool clone) {
    Snapshot original;
    // Deliberately make mode table indices different from path indices.
    original.modes.resize(3);
    output(original, false, sideAware);
    output(original, true, mainAware);
    assert(original.decode() && original.desktop.size() == 2);
    assert(original.desktop[1].primary() && original.desktop[1].connector == L"panel");
    assert(original.desktop[0].mode.hz == 75 && !original.desktop[0].primary());
    const unsigned edge = clone ? 3840 : 2560;
    auto desired = resizePrimary(original.desktop, edge, edge * 9 / 16);
    assert(desired.size() == 2 && desired[0].mode.x == int(edge));
    Path spare{};
    spare.sourceInfo.adapterId = spare.targetInfo.adapterId = LUID{19, 0};
    spare.sourceInfo.id = 13;
    spare.targetInfo.id = 14;
    spare.flags = DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE;
    spare.targetInfo.targetAvailable = TRUE;
    Request request{desired, std::nullopt, 60};
    if (clone)
        request.mirror = key(spare);
    auto next = original;
    const bool ok = next.configure(request, spare);
    assert(ok == (!clone || mainAware));
    if (!ok)
        return;
    assert(next.paths.size() == 2u + clone);
    const auto& side = next.paths[0];
    const auto& main = next.paths[1];
    assert(next.modes.at(sourceIndex(side)).sourceMode.position.x == int(edge));
    assert(next.modes.at(targetIndex(side)).id == 5 && side.targetInfo.refreshRate.Numerator == 75);
    assert(side.targetInfo.rotation == DISPLAYCONFIG_ROTATION_ROTATE90);
    if (sideAware)
        assert(next.modes.at(side.targetInfo.desktopModeInfoIdx).infoType ==
               DISPLAYCONFIG_MODE_INFO_TYPE_DESKTOP_IMAGE);
    const auto& desktop = next.modes.at(sourceIndex(main)).sourceMode;
    assert(desktop.width == edge && desktop.height == edge * 9 / 16 && !desktop.position.x &&
           !desktop.position.y);
    assert(next.modes.size() == size_t(3 + sideAware + 2 * clone));
    if (clone) {
        assert(next.modes.at(targetIndex(main)).targetMode.targetVideoSignalInfo.activeSize.cx == 1920);
        assert(main.targetInfo.desktopModeInfoIdx == DISPLAYCONFIG_PATH_DESKTOP_IMAGE_IDX_INVALID);
        const auto& extra = next.paths.back();
        const auto& src = next.modes.at(sourceIndex(extra));
        assert((extra.flags & DISPLAYCONFIG_PATH_ACTIVE) && key(extra) == *request.mirror);
        assert(src.id == 13 && luid(src.adapterId) == 19 && src.sourceMode.width == edge &&
               !src.sourceMode.position.x);
        assert(extra.targetInfo.modeInfoIdx == DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
        auto occupied = spare;
        occupied.flags |= DISPLAYCONFIG_PATH_ACTIVE;
        auto unsafe = original;
        assert(!unsafe.configure(request, occupied));
    } else {
        assert(main.targetInfo.modeInfoIdx == DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
    }
    // The saved restoration snapshot must remain untouched by compaction.
    assert(original.modes.at(sourceIndex(original.paths[1])).sourceMode.width == 1920);
    auto corrupt = original;
    corrupt.paths[0].targetInfo.modeInfoIdx = 0xeeeeeeee;
    assert(!corrupt.compact());
}
} // namespace
int main() {
    for (bool primary : {true, false})
        for (bool secondary : {true, false})
            for (bool clone : {true, false})
                check(primary, secondary, clone);
    puts("PASS Win64 CCD mode indices, virtual clone, 75Hz portrait, invalid paths and rollback snapshot");
}
