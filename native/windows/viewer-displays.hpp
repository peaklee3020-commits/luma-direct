#pragma once

// All display controls belong to this viewer. A session never changes
// settings or the display selection of our own inbound share.
void App::releaseDisplayInput() {
    // A native tab can take and return focus between button down and the
    // selection notification. Send one reset for the actual held input.
    if (mouseButtons || relative || capturedF5 || capturedF6 ||
        std::any_of(std::begin(pressed), std::end(pressed), [](bool down) { return down; }))
        release();
}
void App::refreshDisplays() {
    if (!viewer || !outbound.active() || !outbound.link->s)
        return;
    const auto latest = ld_displays(outbound.link->s);
    const bool busy = latest.pending || (latest.active && latest.active != outbound.link->displayedSource) ||
                      (outbound.recovering && latest.count > 1);
    // All fields of the C snapshot are fixed-width integers. Ignore unused
    // slots, which have no bearing on the layout.
    if (busy == displayBusy && displays.count == latest.count && displays.active == latest.active &&
        displays.pending == latest.pending &&
        !memcmp(displays.displays, latest.displays, displayUI::count(latest) * sizeof(LDDisplay)))
        return;
    const bool changed = displays.active && latest.active != displays.active;
    if ((busy && !displayBusy) || changed)
        releaseDisplayInput();
    displays = latest;
    displayBusy = busy;
    RECT area{};
    if (GetClientRect(viewer, &area) && !IsRectEmpty(&area)) {
        auto text = dockText;
        auto right = dockX;
        layoutTools(area.right, area.bottom - (fullscreen ? 0 : vpx(44)));
        if (!fullscreen && (text != dockText || right != dockX)) {
            area.top = area.bottom - vpx(44);
            InvalidateRect(viewer, &area, FALSE);
        }
    }
}
void App::selectDisplay(unsigned id) {
    if (!viewer || viewerParked || !outbound.active() || !outbound.link->s || outbound.recovering || !id ||
        id == displays.active || changingDisplay() ||
        displayUI::indexOf(displays, id) >= displayUI::count(displays))
        return;
    releaseDisplayInput();
    ld_select_display(outbound.link->s, id);
    refreshDisplays();
    SetFocus(viewer);
    if (fullscreen)
        viewerBar::show(true);
}
wstring App::viewerDetails() const {
    // Do this at click time rather than waiting for the next statistics
    // tick. The child is laid out in per-monitor device pixels, including
    // letterboxing. In 1:1 mode intersect its extent with the visible client.
    Size shown{};
    auto& link = outbound.link;
    const bool waiting = displays.active && link->displayedSource != displays.active;
    Size received = waiting ? Size{} : Size{link->width.load(), link->height.load()};
    RECT area{}, picture{}, clipped{};
    if (received.w && received.h && videoW == received.w && videoH == received.h &&
        GetClientRect(viewer, &area) && GetClientRect(video, &picture)) {
        if (!fullscreen)
            area.bottom -= vpx(44);
        MapWindowPoints(video, viewer, reinterpret_cast<POINT*>(&picture), 2);
        if (IntersectRect(&clipped, &picture, &area))
            shown = {unsigned(clipped.right - clipped.left), unsigned(clipped.bottom - clipped.top)};
    }
    auto info = displayUI::resolution(outbound.quality, received, shown, viewport.nativePixels, displays);
    if (!waiting && !outbound.summary.empty())
        info += L"\r\n\r\n" + outbound.summary;
    return info;
}

static void appendDisplays(HMENU menu, const LDDisplayList& screens, bool busy) {
    if (screens.count < 2)
        return;
    for (unsigned i = 0; i < displayUI::count(screens); ++i) {
        auto& d = screens.displays[i];
        auto item = displayUI::sourceLabel(screens, i);
        if (d.id == screens.pending || (busy && d.id == screens.active && !screens.pending))
            item += L"  ·  切换中";
        auto flags = MF_STRING | (d.id == screens.active ? MF_CHECKED : 0) |
                     (busy || d.id == screens.active ? MF_GRAYED : 0);
        AppendMenuW(menu, flags, viewerBar::menuBase + i, item.c_str());
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
}
